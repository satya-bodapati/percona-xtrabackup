########################################################################
# Snapshot backups: the --snapshot-command transport. Every way the
# command can fail ends the backup with the right reason, no
# xtrabackup_info, no lock held and no child process left.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

start_server
snapshot_init

$MYSQL $MYSQL_ARGS -e "CREATE TABLE t1 (id INT PRIMARY KEY)" test

n=0

# Create a snapshot command.
# $1 - name
# stdin - body of the script
function make_command()
{
    local script=$topdir/$1
    echo '#!/bin/bash' > $script
    cat >> $script
    chmod 755 $script
}

# Run a snapshot backup that must fail and check what it leaves behind.
# $1 - reason code expected
# $2 - text expected in the error
# rest - options of the backup
function failed_backup()
{
    local reason=$1
    local message=$2
    shift 2
    n=$((n + 1))
    local stream=$topdir/failed_$n.xbstream
    local log=$topdir/failed_$n.log

    vlog "===> expecting failure '$reason': $@"
    set +e
    $XB_BIN $XB_ARGS --backup --snapshot $SNAPSHOT_STREAM "$@" \
        > $stream 2> $log
    local rc=$?
    set -e
    cat $log

    [ $rc -ne 0 ] || die "The backup succeeded: $@"
    grep -q "Snapshot backup failed ($reason)" $log ||
        die "Expected failure reason '$reason'"
    grep -q -- "$message" $log || die "Expected '$message' in the error"
    snapshot_assert_incomplete $stream

    # No lock is left: DDL completes at once
    run_cmd timeout 20 $MYSQL $MYSQL_ARGS \
        -e "ALTER TABLE t1 ADD COLUMN c$n INT" test
}

vlog "Non-zero exit status"
make_command exit_1 <<EOF
echo snap-1
exit 1
EOF
failed_backup aborted "exited with status 1" --snapshot-command=$topdir/exit_1

vlog "Killed by a signal"
make_command killed <<EOF
kill -9 \$\$
EOF
failed_backup peer_lost "was killed by signal 9" \
              --snapshot-command=$topdir/killed

vlog "Empty output"
make_command empty <<EOF
exit 0
EOF
failed_backup protocol "printed no snapshot ID" --snapshot-command=$topdir/empty

vlog "Invalid snapshot ID"
make_command bad_id <<EOF
echo 'snap 1; rm -rf x'
EOF
failed_backup protocol "invalid snapshot ID" --snapshot-command=$topdir/bad_id

vlog "A line that is not metadata"
make_command chatter <<EOF
echo 'Snapshot created.'
echo snap-1
EOF
failed_backup protocol "neither key=value nor the last line" \
              --snapshot-command=$topdir/chatter

vlog "Invalid metadata key"
make_command bad_key <<EOF
echo 'Provider=ebs'
echo snap-1
EOF
failed_backup protocol "has characters outside a-z 0-9 _" \
              --snapshot-command=$topdir/bad_key

vlog "Metadata value that is too long"
make_command long_value <<EOF
printf 'provider=%0300d\n' 1
echo snap-1
EOF
failed_backup protocol "longer than 255 bytes" \
              --snapshot-command=$topdir/long_value

vlog "More than 64 KiB of output"
make_command large <<EOF
head -c 100000 /dev/zero | tr '\0' 'a'
echo
echo snap-1
EOF
failed_backup protocol "more than 64 KiB" --snapshot-command=$topdir/large

vlog "Timeout with a command that ignores SIGTERM"
make_command stubborn <<EOF
trap '' TERM
echo \$\$ > $topdir/stubborn.pid
sleep 600 &
echo \$! > $topdir/stubborn_child.pid
wait
EOF
start_time=`date +%s`
failed_backup timeout "did not finish in time" \
              --snapshot-command=$topdir/stubborn --snapshot-timeout=3
elapsed=$((`date +%s` - start_time))
[ $elapsed -lt 60 ] || die "The timeout took $elapsed seconds"
for f in stubborn.pid stubborn_child.pid ; do
    if kill -0 `cat $topdir/$f` 2>/dev/null ; then
        die "Process `cat $topdir/$f` of the snapshot command is still running"
    fi
done

vlog "SIGTERM to xtrabackup during the hand-off"
make_command slow <<EOF
echo \$\$ > $topdir/slow.pid
sleep 600
EOF
$XB_BIN $XB_ARGS --backup --snapshot $SNAPSHOT_STREAM \
    --snapshot-command=$topdir/slow > $topdir/term.xbstream 2> $topdir/term.log &
xb_pid=$!
i=0
while [ ! -f $topdir/slow.pid ] ; do
    sleep 1
    i=$((i + 1))
    [ $i -lt 60 ] || die "The snapshot command was not started"
done
kill -SIGTERM $xb_pid
set +e
wait $xb_pid
rc=$?
set -e
cat $topdir/term.log
[ $rc -ne 0 ] || die "xtrabackup exited with 0 after SIGTERM"
sleep 1
if kill -0 `cat $topdir/slow.pid` 2>/dev/null ; then
    die "The snapshot command survived the SIGTERM to xtrabackup"
fi
snapshot_assert_incomplete $topdir/term.xbstream
run_cmd timeout 20 $MYSQL $MYSQL_ARGS \
    -e "ALTER TABLE t1 ADD COLUMN after_term INT" test

vlog "A command that succeeds, with metadata and a wait command"
make_command good <<EOF
[ "\$PXB_SNAPSHOT_MODE" = "keep" ] || exit 5
[ -d "\$PXB_DATADIR" ] || exit 6
echo "provider=test"
echo "region=eu-west-1"
echo "snap-\$PXB_BACKUP_ID"
EOF
make_command wait_ok <<EOF
echo "\$PXB_SNAPSHOT_ID" > $topdir/waited_for
EOF
xtrabackup --backup --snapshot $SNAPSHOT_STREAM \
           --snapshot-command=$topdir/good \
           --snapshot-wait-command=$topdir/wait_ok > $topdir/good.xbstream
snapshot_extract_stash $topdir/good.xbstream $topdir/stash_good
[ -f $topdir/stash_good/xtrabackup_info ] ||
    die "The successful backup has no xtrabackup_info"
grep -q "^snap-[0-9a-f-]*$" $topdir/waited_for ||
    die "The wait command did not get PXB_SNAPSHOT_ID"

vlog "The stash metadata describes the snapshot"
info=$topdir/stash_good/xtrabackup_snapshot_info
cat $info
snap_id=`cat $topdir/waited_for`
uuid=${snap_id#snap-}
for line in "version = 1" "mode = keep" "backup_uuid = $uuid" \
            "snapshot_id = $snap_id" "transport = command" \
            "datadir = $MYSQLD_DATADIR" "meta.provider = test" \
            "meta.region = eu-west-1" ; do
    grep -qx -- "$line/\?" $info || die "xtrabackup_snapshot_info lacks '$line'"
done
grep -q "^ready_time = 20[0-9-]*T[0-9:]*Z$" $info || die "No ready_time"
grep -q "^done_time = 20[0-9-]*T[0-9:]*Z$" $info || die "No done_time"
grep -q "^rocksdb_checkpoint" $info &&
    die "rocksdb_checkpoint recorded on a server without MyRocks"

from_lsn=`get_field $info from_lsn`
lsn_end=`get_field $info lsn_end`
[ "$from_lsn" -le "$lsn_end" ] || die "from_lsn $from_lsn is after lsn_end $lsn_end"
[ "$lsn_end" = "`get_field $topdir/stash_good/xtrabackup_checkpoints last_lsn`" ] ||
    die "lsn_end differs from last_lsn in xtrabackup_checkpoints"
[ "`get_field $topdir/stash_good/xtrabackup_checkpoints backup_type`" = "full-backuped" ] ||
    die "backup_type changed"

grep -qx "snapshot_mode = keep" $topdir/stash_good/xtrabackup_info ||
    die "xtrabackup_info lacks snapshot_mode"
grep -qx "snapshot_id = $snap_id" $topdir/stash_good/xtrabackup_info ||
    die "xtrabackup_info lacks snapshot_id"
[ "`get_field $topdir/stash_good/xtrabackup_info uuid`" = "$uuid" ] ||
    die "The uuid in xtrabackup_info differs from backup_uuid"
grep -qx 'innodb_doublewrite_dir="\."' $topdir/stash_good/backup-my.cnf ||
    die "backup-my.cnf lacks innodb_doublewrite_dir"

vlog "No command path is stored in the stash"
if grep -r -l -a -e "$topdir/good" -e "$topdir/wait_ok" $topdir/stash_good ; then
    die "A command path was written into the stash"
fi
grep -q "snapshot-command=\.\.\." $topdir/stash_good/xtrabackup_info ||
    die "The command path is not masked in tool_command"

vlog "An ordinary backup has none of this"
xtrabackup --backup --target-dir=$topdir/ordinary
[ ! -f $topdir/ordinary/xtrabackup_snapshot_info ] ||
    die "An ordinary backup wrote xtrabackup_snapshot_info"
grep -q "^snapshot_" $topdir/ordinary/xtrabackup_info &&
    die "xtrabackup_info of an ordinary backup mentions a snapshot"
grep -q "doublewrite" $topdir/ordinary/backup-my.cnf &&
    die "backup-my.cnf of an ordinary backup has innodb_doublewrite_dir"

vlog "A wait command that fails"
make_command wait_fail <<EOF
exit 2
EOF
run_cmd_expect_failure $XB_BIN $XB_ARGS --backup --snapshot \
    $SNAPSHOT_STREAM --snapshot-command=$topdir/good \
    --snapshot-wait-command=$topdir/wait_fail > /dev/null
