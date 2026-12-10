########################################################################
# A redo copy that fails while it drains the last of the redo, after the
# consistency point is fixed, must fail the backup. It used to go
# unnoticed: the backup wrote xtrabackup_info and reported success with
# redo that ended before the LSN it claimed.
########################################################################

. inc/common.sh

require_debug_pxb_version

start_server

$MYSQL $MYSQL_ARGS -e "CREATE TABLE t1 (id INT PRIMARY KEY)" test

run_cmd_expect_failure $XB_BIN $XB_ARGS --backup --target-dir=$topdir/backup \
    --debug=d,redo_copy_fail_at_stop

grep -q "log copying failed: the redo log was copied up to LSN" $OUTFILE ||
    die "The backup did not report the redo copy failure"
[ ! -f $topdir/backup/xtrabackup_info ] ||
    die "A backup with an incomplete redo copy wrote xtrabackup_info"

vlog "A backup without the failure succeeds"
xtrabackup --backup --target-dir=$topdir/good
[ -f $topdir/good/xtrabackup_info ] || die "The backup is incomplete"
