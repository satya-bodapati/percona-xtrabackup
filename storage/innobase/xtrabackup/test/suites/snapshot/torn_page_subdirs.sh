########################################################################
# Snapshot backups on a server that keeps its undo tablespaces and its
# doublewrite files in subdirectories of the datadir, with a torn page in
# the snapshot.
#
# backup-my.cnf records both directories relative to the datadir, and
# --prepare finds the doublewrite files there and repairs the page. The
# torn page is made by hand in the datadir image: a good copy of the page
# goes into a doublewrite file, then half of the page is overwritten.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

PAGE_SIZE=16384
# First leaf page of the clustered index of t1; every row is updated while
# the backup runs, so the copied redo has records for it.
TORN_PAGE=5

MYSQLD_EXTRA_MY_CNF_OPTS="
innodb_undo_directory=undo_sub
innodb_doublewrite_dir=dblwr_sub
"

start_server
snapshot_init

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

[ -d $MYSQLD_DATADIR/undo_sub ] || die "The server has no undo_sub directory"
# The server puts a # in front of a relative doublewrite directory
[ -d "$MYSQLD_DATADIR/#dblwr_sub" ] ||
    die "The server has no #dblwr_sub directory"

innodb_wait_for_flush_all

# Update every row of t1 over and over until the backup is done. The loop
# also ends when the test itself is gone, so that a failed run leaves no
# client behind that would write to the server of the next run.
rm -f $topdir/update_stop
(
    i=0
    while [ ! -f $topdir/update_stop ] && kill -0 $$ 2>/dev/null ; do
        i=$((i + 1))
        $MYSQL $MYSQL_ARGS -e "UPDATE t1 SET c = REPEAT('$((i % 10))', 200)" \
            test > /dev/null 2>&1
        # Keep the redo volume small: the server must not recycle redo
        # files before the copier has read them
        sleep 0.3
    done
) &
update_pid=$!

snapshot_make_command $topdir/snap_cmd $topdir/snap 2
xtrabackup --backup --snapshot --snapshot-command=$topdir/snap_cmd \
           $SNAPSHOT_STREAM > $topdir/stash.xbstream
snapshot_extract_stash $topdir/stash.xbstream $topdir/stash

touch $topdir/update_stop
wait $update_pid

vlog "backup-my.cnf records the directories relative to the datadir"
cat $topdir/stash/backup-my.cnf
grep -qx 'innodb_undo_directory="undo_sub"' $topdir/stash/backup-my.cnf ||
    die "backup-my.cnf lacks the relative undo directory"
grep -qx 'innodb_doublewrite_dir="#dblwr_sub"' $topdir/stash/backup-my.cnf ||
    die "backup-my.cnf lacks the relative doublewrite directory"

# The state at the consistency point is not the final state of the source:
# compare with the source after replaying its binary log instead.
$MYSQL $MYSQL_ARGS -e "FLUSH BINARY LOGS"
record_db_state test
binlog_file=`awk '{print $1}' $topdir/stash/xtrabackup_binlog_info`
binlog_pos=`awk '{print $2}' $topdir/stash/xtrabackup_binlog_info`
mkdir $topdir/source_binlog
binlogs=""
for f in `ls $MYSQLD_DATADIR/mysql-bin.[0-9]* | sort` ; do
    if [[ `basename $f` > $binlog_file || `basename $f` == $binlog_file ]] ; then
        cp $f $topdir/source_binlog/
        binlogs="$binlogs $topdir/source_binlog/`basename $f`"
    fi
done
stop_server

vlog "Tearing page $TORN_PAGE of t1.ibd in the datadir image"
ibd=$topdir/snap/test/t1.ibd
dblwr="$topdir/snap/#dblwr_sub/#ib_${PAGE_SIZE}_0.dblwr"
[ -f "$dblwr" ] || die "The image has no doublewrite file in #dblwr_sub"
cp -a $topdir/snap $topdir/snap_no_copy

run_cmd dd if=$ibd of="$dblwr" bs=$PAGE_SIZE skip=$TORN_PAGE count=1
run_cmd dd if=/dev/urandom of=$ibd bs=$((PAGE_SIZE / 2)) \
        seek=$((TORN_PAGE * 2 + 1)) count=1 conv=notrunc

snapshot_restore_keep $topdir/snap $topdir/stash

egrep -q "Recovered page \[page id: space=[0-9]+, page number=$TORN_PAGE\] from the doublewrite buffer" $OUTFILE ||
    die "The torn page was not repaired from the doublewrite file"
if ls "$topdir/snap/#dblwr_sub"/#ib_*.dblwr 2>/dev/null ; then
    die "Doublewrite files were not removed after --prepare"
fi
[ -f $topdir/snap/undo_sub/undo_001 ] ||
    die "The undo tablespaces are not in undo_sub after --prepare"

rm -rf "${MYSQLD_DATADIR:?}"
mv $topdir/snap $MYSQLD_DATADIR
start_server

$MYSQL $MYSQL_ARGS -e "CHECK TABLE t1" test | grep -q "OK" ||
    die "CHECK TABLE t1 failed after the repair"
run_cmd mysqlbinlog --start-position=$binlog_pos $binlogs > $topdir/replay.sql
run_cmd $MYSQL $MYSQL_ARGS < $topdir/replay.sql
verify_db_state test
stop_server

vlog "The same torn page without a doublewrite copy fails, naming the page"
ibd=$topdir/snap_no_copy/test/t1.ibd
rm -f "$topdir/snap_no_copy/#dblwr_sub"/#ib_*.dblwr
run_cmd dd if=/dev/urandom of=$ibd bs=$((PAGE_SIZE / 2)) \
        seek=$((TORN_PAGE * 2 + 1)) count=1 conv=notrunc
mkdir $topdir/snap_no_copy/.pxb_stash
cp -a $topdir/stash/. $topdir/snap_no_copy/.pxb_stash/
run_cmd_expect_failure $XB_BIN $XB_ARGS --prepare \
    --target-dir=$topdir/snap_no_copy
egrep -q "Page \[page id: space=[0-9]+, page number=$TORN_PAGE\] of the snapshot backup is corrupt" $OUTFILE ||
    die "The failure does not name the torn page"
