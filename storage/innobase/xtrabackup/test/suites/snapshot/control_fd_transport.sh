########################################################################
# Snapshot backups: the --snapshot-control-fd transport. A driver holds
# the other end of a socketpair, as the operator sidecar would, and plays
# each way the hand-off can go.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

start_server
snapshot_init

$MYSQL $MYSQL_ARGS -e "CREATE TABLE t1 (id INT PRIMARY KEY)" test

DRIVER="python3 inc/snapshot_fd_driver.py"
n=0

# Run a snapshot backup through the driver; it must fail.
# $1 - scenario of the driver
# $2 - reason code expected in the failed line
# rest - extra options of the backup
function failed_handoff()
{
    local scenario=$1
    local reason=$2
    shift 2
    n=$((n + 1))
    local stream=$topdir/$scenario.xbstream
    local log=$topdir/$scenario.log

    vlog "===> scenario $scenario, expecting reason $reason"
    set +e
    $DRIVER $scenario -- $XB_BIN $XB_ARGS --backup --snapshot \
        $SNAPSHOT_STREAM "$@" > $stream 2> $log
    local rc=$?
    set -e
    cat $log

    [ $rc -ne 0 ] || die "The backup succeeded in scenario $scenario"
    [ $rc -ne 99 ] || die "xtrabackup did not follow the protocol"
    grep -q "Snapshot backup failed ($reason)" $log ||
        die "Expected failure reason '$reason'"
    if [ "$scenario" != "eof" ] ; then
        grep -q "RECV: {\"v\":1,\"state\":\"failed\",\"reason\":\"$reason\"" $log ||
            die "The peer was not told that the backup failed with '$reason'"
    fi
    snapshot_assert_incomplete $stream

    # No lock is left: DDL completes at once
    run_cmd timeout 20 $MYSQL $MYSQL_ARGS \
        -e "ALTER TABLE t1 ADD COLUMN c$n INT" test
}

vlog "The peer answers done"
$DRIVER done -- $XB_BIN $XB_ARGS --backup --snapshot \
    $SNAPSHOT_STREAM > $topdir/done.xbstream 2> $topdir/done.log ||
    { cat $topdir/done.log ; die "The backup failed in scenario done" ; }
cat $topdir/done.log
snapshot_extract_stash $topdir/done.xbstream $topdir/stash_done

grep -q 'RECV: {"v":1,"state":"ready","backup_id":"[0-9a-f-]*","mode":"keep","from_lsn":[0-9]*,"timeout":300}' \
     $topdir/done.log || die "Unexpected ready line"
grep -q 'RECV: {"v":1,"state":"finishing","snapshot_id":"fd-snap-[0-9a-f-]*"}' \
     $topdir/done.log || die "Unexpected finishing line"
grep -q 'RECV: {"v":1,"state":"done","backup_id":"[0-9a-f-]*","snapshot_id":"fd-snap-[0-9a-f-]*","lsn_end":[0-9]*,"binlog_file":"mysql-bin.[0-9]*","binlog_pos":[0-9]*,"gtid_executed":"[^"]*"}' \
     $topdir/done.log || die "Unexpected done line"
[ -f $topdir/stash_done/xtrabackup_info ] ||
    die "The successful backup has no xtrabackup_info"
grep -qx "transport = control-fd" $topdir/stash_done/xtrabackup_snapshot_info ||
    die "xtrabackup_snapshot_info does not name the control fd transport"
grep -qx "meta.provider = test" $topdir/stash_done/xtrabackup_snapshot_info ||
    die "The metadata sent on the control fd is not in the stash"
grep -q "snapshot-control-fd=\.\.\." $topdir/stash_done/xtrabackup_info ||
    die "The control fd number is not masked in tool_command"

# The coordinates sent to the peer are the ones in the stash
binlog_file=`awk '{print $1}' $topdir/stash_done/xtrabackup_binlog_info`
binlog_pos=`awk '{print $2}' $topdir/stash_done/xtrabackup_binlog_info`
grep -q "\"binlog_file\":\"$binlog_file\",\"binlog_pos\":$binlog_pos," \
     $topdir/done.log ||
    die "The done line does not carry $binlog_file:$binlog_pos"

failed_handoff abort aborted
failed_handoff eof peer_lost
failed_handoff timeout timeout --snapshot-timeout=3
failed_handoff garbage protocol
failed_handoff long protocol
failed_handoff bad_id protocol
failed_handoff bad_meta protocol
failed_handoff wrong_state protocol

vlog "A control fd that is not a socket is refused at start"
run_cmd_expect_failure $XB_BIN $XB_ARGS --backup --snapshot \
    $SNAPSHOT_STREAM --snapshot-control-fd=0 < /dev/null > /dev/null
grep -q "snapshot-control-fd=0 is not a socket" $OUTFILE ||
    die "A control fd that is not a socket was not refused"

run_cmd_expect_failure $XB_BIN $XB_ARGS --backup --snapshot \
    $SNAPSHOT_STREAM --snapshot-control-fd=77 > /dev/null
grep -q "snapshot-control-fd=77 is not an open file descriptor" $OUTFILE ||
    die "A closed control fd was not refused"
