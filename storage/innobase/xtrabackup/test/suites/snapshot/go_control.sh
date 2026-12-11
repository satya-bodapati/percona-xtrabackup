########################################################################
# Snapshot backups driven by the Go reference code in
# contrib/snapshot/go: pxb-snapshot-demo starts xtrabackup with a control
# channel on fd 3 and answers the way the sidecar of an operator does.
#
# The test needs the built program in PXB_SNAPSHOT_DEMO:
#   cd storage/innobase/xtrabackup/contrib/snapshot/go
#   go build -o /tmp/pxb-snapshot-demo ./cmd/pxb-snapshot-demo
#   PXB_SNAPSHOT_DEMO=/tmp/pxb-snapshot-demo ./run.sh -t suites/snapshot/go_control.sh
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

if [ ! -x "${PXB_SNAPSHOT_DEMO:-}" ] ; then
    skip_test "Requires pxb-snapshot-demo in PXB_SNAPSHOT_DEMO"
fi

start_server
snapshot_init

$MYSQL $MYSQL_ARGS test <<EOF
CREATE TABLE t1 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
CREATE TABLE t2 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
EOF

snapshot_start_load 4
sleep 2

# The demo gives its program only PXB_BACKUP_ID, as a controller would
snapshot_make_command $topdir/snap_cmd_inner $topdir/snap 2
cat > $topdir/take_snapshot <<EOF
#!/bin/bash
export PXB_DATADIR=$MYSQLD_DATADIR PXB_SNAPSHOT_MODE=keep
exec $topdir/snap_cmd_inner
EOF
chmod 755 $topdir/take_snapshot

vlog "A backup that the demo completes"
run_cmd $PXB_SNAPSHOT_DEMO -snapshot-exec $topdir/take_snapshot \
    -out $topdir/stash.xbstream -- \
    $XB_BIN $XB_ARGS --backup $SNAPSHOT_STREAM > $topdir/status.json
cat $topdir/status.json
grep -q '"state":"done"' $topdir/status.json || die "The status is not done"
grep -q '"complete":true' $topdir/status.json ||
    die "The status is not complete"
grep -q '"binlog_file":"mysql-bin' $topdir/status.json ||
    die "The status has no binary log position"

snapshot_extract_stash $topdir/stash.xbstream $topdir/stash
grep -q "^transport = control-fd" $topdir/stash/xtrabackup_snapshot_info ||
    die "The backup did not use the control fd"
grep -q "^meta.taken_by = pxb-snapshot-demo" \
     $topdir/stash/xtrabackup_snapshot_info ||
    die "The metadata of the demo is not in xtrabackup_snapshot_info"
snapshot_id=`get_field $topdir/stash/xtrabackup_snapshot_info snapshot_id`
grep -q "\"snapshot_id\":\"$snapshot_id\"" $topdir/status.json ||
    die "The status and the stash name different snapshots"

sleep 1
snapshot_stop_load
snapshot_record_source $topdir/stash test

vlog "A backup whose snapshot program fails"
cat > $topdir/take_snapshot_fails <<EOF
#!/bin/bash
echo "cannot take the snapshot" >&2
exit 1
EOF
chmod 755 $topdir/take_snapshot_fails
run_cmd_expect_failure $PXB_SNAPSHOT_DEMO \
    -snapshot-exec $topdir/take_snapshot_fails \
    -out $topdir/failed.xbstream -- \
    $XB_BIN $XB_ARGS --backup $SNAPSHOT_STREAM > $topdir/failed.json
cat $topdir/failed.json
grep -q '"state":"failed"' $topdir/failed.json ||
    die "The status of the failed backup is not failed"
grep -q '"reason":"aborted"' $topdir/failed.json ||
    die "The failed backup does not have the reason of xtrabackup"
grep -q '"complete":false' $topdir/failed.json ||
    die "The failed backup is complete"
snapshot_assert_incomplete $topdir/failed.xbstream

stop_server

vlog "Restore the completed backup"
snapshot_restore_keep $topdir/snap $topdir/stash
rm -rf "${MYSQLD_DATADIR:?}"
mv $topdir/snap $MYSQLD_DATADIR
start_server
snapshot_replay_and_verify test
