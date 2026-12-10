########################################################################
# Snapshot backups with a prepared XA transaction and with DDL issued
# during the hand-off.
#
# - A transaction in XA PREPARE state across the backup is still prepared
#   after the restore, and can be committed there.
# - DDL issued while xtrabackup waits for the snapshot is blocked until the
#   backup has its consistency point. It is not in the restore, and the
#   binary log of the source brings it there.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

start_server
snapshot_init

$MYSQL $MYSQL_ARGS test <<EOF
CREATE TABLE t1 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
CREATE TABLE t2 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
CREATE TABLE xa_t (id INT PRIMARY KEY, c VARCHAR(20));
INSERT INTO xa_t VALUES (1, 'committed');
XA START 'snap_xa';
INSERT INTO xa_t VALUES (2, 'prepared');
UPDATE xa_t SET c = 'changed' WHERE id = 1;
XA END 'snap_xa';
XA PREPARE 'snap_xa';
EOF

snapshot_start_load 2
sleep 2

# The command says when it has started, then takes the snapshot and waits:
# the DDL below is issued inside the hand-off.
snapshot_make_command $topdir/snap_cmd_inner $topdir/snap 6
cat > $topdir/snap_cmd <<EOF
#!/bin/bash
touch $topdir/handoff_started
exec $topdir/snap_cmd_inner
EOF
chmod 755 $topdir/snap_cmd

rm -f $topdir/handoff_started
xtrabackup --backup --snapshot --snapshot-command=$topdir/snap_cmd \
           $SNAPSHOT_STREAM > $topdir/stash.xbstream &
backup_pid=$!

for i in `seq 1 120` ; do
    [ -f $topdir/handoff_started ] && break
    kill -0 $backup_pid 2>/dev/null || break
    sleep 0.5
done
[ -f $topdir/handoff_started ] || die "The hand-off did not start"
# Let the command finish its copy, during which mysqld is stopped
sleep 2

vlog "DDL during the hand-off"
$MYSQL $MYSQL_ARGS test <<EOF &
CREATE TABLE ddl_new (id INT PRIMARY KEY, c VARCHAR(20));
INSERT INTO ddl_new VALUES (1, 'after the backup');
ALTER TABLE t2 ADD COLUMN d INT DEFAULT 7, ALGORITHM=COPY;
EOF
ddl_pid=$!

sleep 1
# Percona Server blocks it on its table backup lock, MySQL on the instance
# backup lock
waiting=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM INFORMATION_SCHEMA.PROCESSLIST WHERE STATE LIKE 'Waiting for%backup lock'"`
[ "$waiting" -ge 1 ] || die "The DDL is not waiting for the backup lock"
kill -0 $backup_pid 2>/dev/null ||
    die "The backup ended before the DDL was checked"

wait $backup_pid || die "The backup failed"
wait $ddl_pid || die "The DDL failed after the backup"

snapshot_extract_stash $topdir/stash.xbstream $topdir/stash

sleep 1
snapshot_stop_load

vlog "Commit the XA transaction on the source"
$MYSQL $MYSQL_ARGS -e "XA COMMIT 'snap_xa'" test

snapshot_record_source $topdir/stash test
source_t2=`$MYSQL $MYSQL_ARGS -Ns -e "SHOW CREATE TABLE t2" test`
stop_server

snapshot_restore_keep $topdir/snap $topdir/stash

rm -rf "${MYSQLD_DATADIR:?}"
mv $topdir/snap $MYSQLD_DATADIR
start_server

vlog "The XA transaction is still prepared in the restore"
$MYSQL $MYSQL_ARGS -e "XA RECOVER" | grep -q "snap_xa" ||
    die "The prepared XA transaction is not in the restore"

vlog "The DDL is not in the restore"
tables=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_SCHEMA = 'test' AND TABLE_NAME = 'ddl_new'"`
[ "$tables" = "0" ] || die "ddl_new exists in the restore"
columns=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM INFORMATION_SCHEMA.COLUMNS WHERE TABLE_SCHEMA = 'test' AND TABLE_NAME = 't2' AND COLUMN_NAME = 'd'"`
[ "$columns" = "0" ] || die "t2 has the column d in the restore"

# The replay runs the DDL and XA COMMIT 'snap_xa'
snapshot_replay_and_verify test

restored_t2=`$MYSQL $MYSQL_ARGS -Ns -e "SHOW CREATE TABLE t2" test`
[ "$source_t2" = "$restored_t2" ] ||
    die "t2 differs from the source after the replay"
xa_rows=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT CONCAT(id, ':', c) FROM xa_t ORDER BY id" test | tr '\n' ' '`
[ "$xa_rows" = "1:changed 2:prepared " ] ||
    die "xa_t has '$xa_rows' after XA COMMIT"
if $MYSQL $MYSQL_ARGS -e "XA RECOVER" | grep -q "snap_xa" ; then
    die "The XA transaction is still prepared after the replay"
fi
