########################################################################
# Snapshot backups: --prepare repairs a torn page from the doublewrite
# files of the backup before it applies redo to it.
#
# The torn page is made by hand. A good image of one page of test/t1.ibd
# is stored in a doublewrite file, which is a plain array of pages, and
# half of that page in the data file is then overwritten.
########################################################################

. inc/common.sh

require_debug_pxb_version

PAGE_SIZE=16384
# Page 4 is the root of the clustered index of a file-per-table tablespace
# and page 5 is its first leaf. --prepare reads only pages that have redo, so
# the torn page must be one that the UPDATE below changes.
TORN_PAGE=5
RECOVERY="--debug=d,xb_snapshot_recover_torn_pages"

start_server

$MYSQL $MYSQL_ARGS test <<EOF
CREATE TABLE t1 (id INT PRIMARY KEY AUTO_INCREMENT, c VARCHAR(200));
INSERT INTO t1 (c) VALUES (REPEAT('a', 200));
INSERT INTO t1 (c) SELECT c FROM t1;
INSERT INTO t1 (c) SELECT c FROM t1;
INSERT INTO t1 (c) SELECT c FROM t1;
INSERT INTO t1 (c) SELECT c FROM t1;
INSERT INTO t1 (c) SELECT c FROM t1;
INSERT INTO t1 (c) SELECT c FROM t1;
INSERT INTO t1 (c) SELECT c FROM t1;
INSERT INTO t1 (c) SELECT c FROM t1;
EOF

innodb_wait_for_flush_all

# Change every row of t1 while the backup is paused, so that the copied redo
# has records for all its leaf pages.
xtrabackup --backup --target-dir=$topdir/full \
           --debug-sync="data_copy_thread_func" &
job_pid=$!
pid_file=$topdir/full/xtrabackup_debug_sync

wait_for_xb_to_suspend $pid_file
xb_pid=`cat $pid_file`

$MYSQL $MYSQL_ARGS -e "UPDATE t1 SET c = REPEAT('b', 200)" test

vlog "Resuming xtrabackup"
kill -SIGCONT $xb_pid
run_cmd wait $job_pid

checksum=`checksum_table test t1`
vlog "Checksum of test.t1 is $checksum"

stop_server

# Tear page $TORN_PAGE of t1.ibd in a backup directory.
# $1 - backup directory
# $2 - "copy" to keep a good image in a doublewrite file first
function tear_page()
{
    local dir=$1
    local ibd=$dir/test/t1.ibd

    if [ "${2:-}" = "copy" ] ; then
        run_cmd dd if=$ibd of="$dir/#ib_${PAGE_SIZE}_0.dblwr" bs=$PAGE_SIZE \
                skip=$TORN_PAGE count=1
    fi
    # Overwrite the second half of the page
    run_cmd dd if=/dev/urandom of=$ibd bs=$((PAGE_SIZE / 2)) \
            seek=$((TORN_PAGE * 2 + 1)) count=1 conv=notrunc
}

cp -a $topdir/full $topdir/no_copy

vlog "Case 1: torn page with a doublewrite copy is repaired"
tear_page $topdir/full copy

xtrabackup --prepare --target-dir=$topdir/full $RECOVERY

egrep -q "Recovered page \[page id: space=[0-9]+, page number=$TORN_PAGE\] from the doublewrite buffer" $OUTFILE ||
    die "The torn page was not repaired from the doublewrite file"

if ls $topdir/full/#ib_*.dblwr 2>/dev/null ; then
    die "Doublewrite files were not removed after --prepare"
fi

rm -rf "${MYSQLD_DATADIR:?}"/*
xtrabackup --copy-back --target-dir=$topdir/full
start_server

checksum_restored=`checksum_table test t1`
[ "$checksum" = "$checksum_restored" ] ||
    die "Checksum mismatch: $checksum before, $checksum_restored restored"
$MYSQL $MYSQL_ARGS -e "CHECK TABLE t1" test | grep -q "OK" ||
    die "CHECK TABLE failed on the restored table"
stop_server

vlog "Case 2: torn page without a doublewrite copy fails, naming the page"
tear_page $topdir/no_copy
run_cmd_expect_failure $XB_BIN $XB_ARGS --prepare \
    --target-dir=$topdir/no_copy $RECOVERY
egrep -q "Page \[page id: space=[0-9]+, page number=$TORN_PAGE\] of the snapshot backup is corrupt" $OUTFILE ||
    die "The failure does not name the torn page"
