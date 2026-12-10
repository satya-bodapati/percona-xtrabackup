########################################################################
# Snapshot backups: a failed hand-off leaves nothing behind. The backup
# exits non-zero, writes no xtrabackup_info and holds no lock, so DDL
# works again at once.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

require_debug_pxb_version

start_server
snapshot_init

$MYSQL $MYSQL_ARGS -e "CREATE TABLE t1 (id INT PRIMARY KEY)" test

# Run a snapshot backup whose hand-off fails, and check the aftermath.
# $1 - debug keyword that makes the test transport fail
# $2 - text expected in the error
function failed_handoff()
{
    local keyword=$1
    local message=$2
    local dir=$topdir/xb_tmp

    $XB_BIN $XB_ARGS --backup --snapshot-mode=keep \
        --snapshot-command=/bin/true --debug-sync=snapshot_handoff \
        --debug=d,$keyword $SNAPSHOT_STREAM \
        > $topdir/$keyword.xbstream 2> $topdir/$keyword.log &
    local job_pid=$!

    wait_for_xb_to_suspend $dir/xtrabackup_debug_sync

    # DDL is blocked while xtrabackup waits for the snapshot
    $MYSQL $MYSQL_ARGS -e "ALTER TABLE t1 ADD COLUMN ${keyword} INT" test &
    local ddl_pid=$!
    sleep 2
    kill -0 $ddl_pid 2>/dev/null ||
        die "DDL was not blocked during the hand-off"

    kill -SIGCONT `cat $dir/xtrabackup_debug_sync`

    set +e
    wait $job_pid
    local rc=$?
    set -e
    cat $topdir/$keyword.log

    [ $rc -ne 0 ] || die "The backup succeeded although the hand-off failed"
    grep -q "Snapshot backup failed ($message)" $topdir/$keyword.log ||
        die "Expected failure reason '$message'"
    snapshot_assert_incomplete $topdir/$keyword.xbstream

    # The lock is gone: the blocked DDL completes
    run_cmd wait $ddl_pid
    $MYSQL $MYSQL_ARGS -Ns -e "SHOW CREATE TABLE t1" test | grep -q $keyword ||
        die "The DDL did not complete after the failed hand-off"
}

vlog "The snapshot taker aborts"
failed_handoff snapshot_handoff_abort "aborted"

vlog "The snapshot taker reports an invalid snapshot ID"
failed_handoff snapshot_handoff_bad_id "protocol"

vlog "An ordinary backup still works afterwards"
xtrabackup --backup --target-dir=$topdir/full
[ -f $topdir/full/xtrabackup_info ] || die "The ordinary backup is incomplete"
