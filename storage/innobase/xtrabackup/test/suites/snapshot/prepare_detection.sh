########################################################################
# Snapshot backups: what --prepare makes of the directory it is given.
#  - a stash alone is refused, with an explanation;
#  - a stash without xtrabackup_info is refused as incomplete;
#  - a datadir that is older or newer than the stash fails the window
#    check;
#  - an interrupted assembly can be run again;
#  - a prepared snapshot backup can be prepared again;
#  - an ordinary backup is prepared as before.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

start_server
snapshot_init

$MYSQL $MYSQL_ARGS test <<SQL
CREATE TABLE t1 (id INT PRIMARY KEY AUTO_INCREMENT, c VARCHAR(100));
INSERT INTO t1 (c) VALUES ('one'), ('two'), ('three');
SQL

vlog "An image taken long before the backup"
snapshot_take_simulated $topdir/stale
$MYSQL $MYSQL_ARGS -e "INSERT INTO t1 (c) SELECT REPEAT('x', 100) FROM t1" test
# A clean shutdown moves the checkpoint past everything in the stale image
shutdown_server
start_server
$MYSQL $MYSQL_ARGS -e "INSERT INTO t1 (c) VALUES ('after restart')" test

snapshot_make_command $topdir/snap_cmd $topdir/snap 0
xtrabackup --backup --snapshot --snapshot-command=$topdir/snap_cmd \
           $SNAPSHOT_STREAM > $topdir/stash.xbstream
snapshot_extract_stash $topdir/stash.xbstream $topdir/stash
record_db_state test

vlog "An image taken after the backup, with later changes in it"
$MYSQL $MYSQL_ARGS -e "INSERT INTO t1 (c) SELECT REPEAT('y', 100) FROM t1" test
snapshot_take_simulated $topdir/late
stop_server

# Run a --prepare that must fail.
# $1 - text expected in the error
# rest - options
function prepare_fails()
{
    local message=$1
    shift
    run_cmd_expect_failure $XB_BIN $XB_ARGS --prepare "$@"
    grep -q -- "$message" $OUTFILE || die "Expected '$message'"
}

vlog "A stash alone"
cp -a $topdir/stash $topdir/bare
prepare_fails "Restore the volume from that snapshot first" \
              --target-dir=$topdir/bare

vlog "A data directory that is newer than the stash"
mkdir $topdir/late/.pxb_stash
cp -a $topdir/stash/. $topdir/late/.pxb_stash/
prepare_fails "The snapshot is newer than the stash" --target-dir=$topdir/late
[ -d "$topdir/late/#innodb_redo" ] ||
    die "A failed window check changed the data directory"

vlog "An incomplete stash"
cp -a $topdir/snap $topdir/incomplete
mkdir $topdir/incomplete/.pxb_stash
cp -a $topdir/stash/. $topdir/incomplete/.pxb_stash/
rm $topdir/incomplete/.pxb_stash/xtrabackup_info
prepare_fails "the backup did not complete" --target-dir=$topdir/incomplete
[ -d "$topdir/incomplete/#innodb_redo" ] ||
    die "A refused --prepare changed the data directory"

vlog "A data directory that is older than the stash"
mkdir $topdir/stale/.pxb_stash
cp -a $topdir/stash/. $topdir/stale/.pxb_stash/
prepare_fails "The snapshot is older than the stash" --target-dir=$topdir/stale
[ -d "$topdir/stale/#innodb_redo" ] ||
    die "A failed window check changed the data directory"

# The stop points exist in debug builds only
if $XB_BIN --help 2>&1 | grep -q debug.=name ; then
    for stop in snapshot_assembly_stop_after_delete \
                snapshot_assembly_stop_while_moving ; do
        vlog "Assembly interrupted at $stop, then run again"
        cp -a $topdir/snap $topdir/$stop
        mkdir $topdir/$stop/.pxb_stash
        cp -a $topdir/stash/. $topdir/$stop/.pxb_stash/
        prepare_fails "DEBUG: stopping" --target-dir=$topdir/$stop \
                      --debug=d,$stop
        [ -d $topdir/$stop/.pxb_stash ] ||
            die "The stash directory is gone after an interrupted assembly"
        xtrabackup --prepare --target-dir=$topdir/$stop
        [ ! -d $topdir/$stop/.pxb_stash ] ||
            die "The stash directory was not removed"
        [ "`ls $topdir/$stop/mysql-bin.[0-9]* | wc -l`" = "1" ] ||
            die "The binary log of the stash was lost by the second run"
    done
    restored=$topdir/snapshot_assembly_stop_while_moving
else
    snapshot_restore_keep $topdir/snap $topdir/stash
    restored=$topdir/snap
fi

vlog "A prepared snapshot backup can be prepared again"
xtrabackup --prepare --target-dir=$restored

vlog "The restore has the data of the source"
rm -rf "${MYSQLD_DATADIR:?}"
cp -a $restored $MYSQLD_DATADIR
start_server
verify_db_state test

vlog "An ordinary backup is prepared as before"
xtrabackup --backup --target-dir=$topdir/full
xtrabackup --prepare --target-dir=$topdir/full
[ ! -f $topdir/full/xtrabackup_snapshot_info ] ||
    die "An ordinary backup has xtrabackup_snapshot_info"
