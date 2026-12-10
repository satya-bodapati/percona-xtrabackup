########################################################################
# Helpers for the snapshot backup tests.
#
# CI has no snapshot-capable storage, so the tests use a simulated
# snapshot: mysqld is stopped with SIGSTOP, the datadir is copied and
# mysqld is continued. With the server stopped, the copy is an atomic
# file-level image taken while transactions are in flight.
########################################################################

SNAPSHOT_LOAD_PIDS=""

# In keep mode xtrabackup refuses a local --target-dir on the device of the
# datadir, and the test directories all share one device. The tests stream
# the stash instead, which is also what the Kubernetes operator does.
# --target-dir is then only scratch space. Call snapshot_init after
# start_server, which sets $topdir.
SNAPSHOT_STREAM=""

function snapshot_init()
{
    SNAPSHOT_STREAM="--stream=xbstream --target-dir=$topdir/xb_tmp"
}

########################################################################
# Extract a streamed stash.
# $1 - xbstream file
# $2 - directory to create
########################################################################
function snapshot_extract_stash()
{
    mkdir -p $2
    run_cmd xbstream -x -C $2 < $1
}

########################################################################
# Fail if a stream of a failed backup contains xtrabackup_info, the file
# that marks a stash as complete.
# $1 - xbstream file
########################################################################
function snapshot_assert_incomplete()
{
    if [ -f $1 ] && grep -aq "xtrabackup_info" $1 ; then
        die "A failed backup wrote xtrabackup_info"
    fi
}

########################################################################
# Take a simulated snapshot of the datadir of the current server.
# $1 - directory to create with the image
########################################################################
function snapshot_take_simulated()
{
    local dest=$1
    local mysqld_pid=`cat $MYSQLD_PIDFILE`

    kill -SIGSTOP $mysqld_pid
    # A reflink copy is instant where the filesystem supports it
    cp -a --reflink=auto $MYSQLD_DATADIR $dest
    local rc=$?
    kill -SIGCONT $mysqld_pid
    [ $rc -eq 0 ] || die "Copying the datadir for the simulated snapshot failed"
}

########################################################################
# One client that inserts, updates and deletes in test.t1 and test.t2
# until the stop file appears. It always finishes its current batch, so
# no statement is still running once the client has been waited for.
########################################################################
function snapshot_load_client()
{
    while [ ! -f $topdir/snapshot_load_stop ] ; do
        $MYSQL $MYSQL_ARGS test > /dev/null 2>&1 <<EOF
INSERT INTO t1 (k, c) VALUES (FLOOR(RAND() * 1000), REPEAT('a', 150));
INSERT INTO t2 (k, c) VALUES (FLOOR(RAND() * 1000), REPEAT('b', 150));
BEGIN;
UPDATE t1 SET c = REPEAT('c', 180) WHERE k = FLOOR(RAND() * 1000);
UPDATE t2 SET c = REPEAT('d', 180) WHERE k = FLOOR(RAND() * 1000);
COMMIT;
DELETE FROM t1 WHERE k = FLOOR(RAND() * 1000) LIMIT 2;
INSERT INTO t1 (k, c) SELECT k + 1, c FROM t2 ORDER BY id DESC LIMIT 5;
EOF
    done
}

########################################################################
# Start background clients writing to test.t1 and test.t2.
# $1 - number of clients
########################################################################
function snapshot_start_load()
{
    local n=$1
    local i

    rm -f $topdir/snapshot_load_stop
    for ((i = 0; i < n; i++)) ; do
        snapshot_load_client &
        SNAPSHOT_LOAD_PIDS="$SNAPSHOT_LOAD_PIDS $!"
    done
}

########################################################################
# Stop the background clients.
########################################################################
function snapshot_stop_load()
{
    local pid

    touch $topdir/snapshot_load_stop
    for pid in $SNAPSHOT_LOAD_PIDS ; do
        wait $pid 2>/dev/null || true
    done
    SNAPSHOT_LOAD_PIDS=""
}

########################################################################
# Restore a keep-mode backup: combine a datadir image taken by the
# snapshot with the stash, and prepare it. The image directory becomes a
# datadir the server can start on.
# $1 - datadir image from the snapshot
# $2 - stash directory
########################################################################
function snapshot_restore_keep()
{
    local image=$1
    local stash=$2

    # Assembly by hand, until --prepare detects snapshot backups itself:
    # drop what must not be used from the snapshot, then move the stash in.
    rm -rf "${image:?}/#innodb_redo" "${image:?}/#innodb_temp"
    rm -f "${image:?}"/ibtmp* "${image:?}/auto.cnf"
    rm -f "${image:?}"/mysql-bin.*
    cp -a $stash/. $image/

    xtrabackup --prepare --target-dir=$image \
               --debug=d,xb_snapshot_recover_torn_pages
}

########################################################################
# Write a snapshot command that takes a simulated snapshot: it stops
# mysqld, copies $PXB_DATADIR and continues mysqld, then prints metadata
# and a snapshot ID the way --snapshot-command expects.
# $1 - path of the script to create
# $2 - directory the script creates with the image
# $3 - seconds to wait after the copy, while clients keep writing
########################################################################
function snapshot_make_command()
{
    local script=$1
    local dest=$2
    local delay=${3:-0}

    cat > $script <<SCRIPT
#!/bin/bash
[ -n "\$PXB_BACKUP_ID" ] || exit 3
[ -d "\$PXB_DATADIR" ] || exit 3
[ "\$PXB_SNAPSHOT_MODE" = "keep" -o "\$PXB_SNAPSHOT_MODE" = "export" ] || exit 3
mysqld_pid=\`cat $MYSQLD_PIDFILE\`
kill -SIGSTOP \$mysqld_pid
cp -a --reflink=auto "\$PXB_DATADIR" $dest
rc=\$?
kill -SIGCONT \$mysqld_pid
[ \$rc -eq 0 ] || exit 4
echo "simulated snapshot of \$PXB_DATADIR taken" >&2
sleep $delay
echo "provider=simulated"
echo "mode=\$PXB_SNAPSHOT_MODE"
echo "sim-\$PXB_BACKUP_ID"
SCRIPT
    chmod 755 $script
}
