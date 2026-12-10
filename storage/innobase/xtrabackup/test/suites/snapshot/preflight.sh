########################################################################
# Snapshot backups: the preflight checks refuse a server or a target that
# a snapshot of the data volume cannot cover. They run before the hand-off,
# so the snapshot command is never started.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

remote_dir=$TEST_VAR_ROOT/var1/remote_dir
undo_dir=$TEST_VAR_ROOT/var1/undo_dir
mkdir -p $remote_dir $undo_dir

# Run a snapshot backup that preflight must refuse.
# $1 - text expected in the error
# rest - options of the backup
function refused()
{
    local message=$1
    shift

    rm -f $topdir/snap_cmd_ran
    : > $topdir/refused.log
    vlog "===> expecting refusal '$message'"
    set +e
    $XB_BIN $XB_ARGS --backup --snapshot-mode=keep \
        --snapshot-command=$topdir/snap_cmd "$@" \
        > $topdir/refused.xbstream 2> $topdir/refused.log
    local rc=$?
    set -e
    cat $topdir/refused.log

    [ $rc -ne 0 ] || die "The backup was not refused"
    grep -q "Snapshot backup failed (preflight)" $topdir/refused.log ||
        die "The backup did not fail in preflight"
    grep -q -- "$message" $topdir/refused.log ||
        die "Expected '$message' in the refusal"
    [ ! -f $topdir/snap_cmd_ran ] ||
        die "The snapshot command ran although preflight refused the backup"
    snapshot_assert_incomplete $topdir/refused.xbstream
}

function make_snap_cmd()
{
    cat > $topdir/snap_cmd <<EOF
#!/bin/bash
touch $topdir/snap_cmd_ran
echo snap-1
EOF
    chmod 755 $topdir/snap_cmd
}

vlog "Stash on the device of the datadir"
start_server
snapshot_init
make_snap_cmd
refused "is on the same device as the datadir" --target-dir=$topdir/stash

vlog "The same server passes preflight when the stash is streamed"
xtrabackup --backup --snapshot-mode=keep --snapshot-command=$topdir/snap_cmd \
           $SNAPSHOT_STREAM > $topdir/ok.xbstream
[ -f $topdir/snap_cmd_ran ] || die "The snapshot command did not run"

vlog "User table in a non-transactional engine"
$MYSQL $MYSQL_ARGS -e "CREATE TABLE m1 (a INT) ENGINE=MyISAM" test
refused "Tables in other engines: test.m1 (MyISAM)" $SNAPSHOT_STREAM
$MYSQL $MYSQL_ARGS -e "DROP TABLE m1" test

stop_server

# The mode cannot be switched off while the server runs
for mode in OFF DETECT_ONLY ; do
    vlog "innodb_doublewrite=$mode"
    start_server --innodb_doublewrite=$mode
    snapshot_init
    make_snap_cmd
    refused "innodb_doublewrite is $mode" $SNAPSHOT_STREAM
    stop_server
done

vlog "Tablespace outside the datadir"
start_server --innodb_directories=$remote_dir
snapshot_init
make_snap_cmd
$MYSQL $MYSQL_ARGS -e "CREATE TABLE ext (a INT) DATA DIRECTORY='$remote_dir'" test
refused "is outside the datadir" $SNAPSHOT_STREAM
$MYSQL $MYSQL_ARGS -e "DROP TABLE ext" test
stop_server

vlog "Undo directory outside the datadir"
rm -rf "${MYSQLD_DATADIR:?}"
MYSQLD_EXTRA_MY_CNF_OPTS="
innodb_undo_directory=$undo_dir
"
start_server
snapshot_init
make_snap_cmd
# The undo tablespaces themselves are found first, as tablespace files
refused "undo_dir/undo_00[0-9]' is outside the datadir" $SNAPSHOT_STREAM
