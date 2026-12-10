########################################################################
# Snapshot backups: every refused combination of the --snapshot-* options
# fails at option parsing with a message that says why.
########################################################################

. inc/common.sh

start_server

snap_cmd=$topdir/snap_cmd
cat > $snap_cmd <<EOF
#!/bin/bash
echo test-snap
EOF
chmod 755 $snap_cmd

# Run a backup that must be refused, and check the reason.
# $1 - text expected in the error message
# rest - options of the backup
function refused()
{
    local message=$1
    shift

    : > $topdir/refused.log
    vlog "===> expecting '$message' from: $@"
    set +e
    $XB_BIN $XB_ARGS --backup --target-dir=$topdir/backup "$@" \
        > $topdir/refused.log 2>&1
    local rc=$?
    set -e
    cat $topdir/refused.log
    [ $rc -ne 0 ] || die "xtrabackup accepted: $@"
    grep -q -- "$message" $topdir/refused.log ||
        die "Expected '$message' for: $@"
    [ ! -f $topdir/backup/xtrabackup_info ] ||
        die "A refused backup wrote xtrabackup_info"
}

KEEP="--snapshot-mode=keep --snapshot-command=$snap_cmd"

vlog "Mode needs exactly one transport"
refused "requires --snapshot-control-fd or --snapshot-command" \
        --snapshot-mode=keep
refused "are mutually exclusive" \
        --snapshot-mode=keep --snapshot-control-fd=3 \
        --snapshot-command=$snap_cmd
refused "Invalid --snapshot-mode argument" \
        --snapshot-mode=copy --snapshot-command=$snap_cmd

vlog "Other snapshot options need the mode"
refused "snapshot-control-fd requires --snapshot-mode" --snapshot-control-fd=3
refused "snapshot-command requires --snapshot-mode" \
        --snapshot-command=$snap_cmd
refused "snapshot-timeout requires --snapshot-mode" --snapshot-timeout=10
refused "snapshot-mount-command requires --snapshot-mode" \
        --snapshot-mount-command=$snap_cmd
refused "snapshot-delete-command requires --snapshot-mode" \
        --snapshot-delete-command=$snap_cmd
refused "snapshot-wait-command requires --snapshot-mode" \
        --snapshot-wait-command=$snap_cmd

vlog "Command options cannot be combined with the control fd"
for option in mount delete wait ; do
    refused "snapshot-$option-command cannot be used with --snapshot-control-fd" \
            --snapshot-mode=keep --snapshot-control-fd=3 \
            --snapshot-$option-command=$snap_cmd
done

vlog "Options a snapshot backup cannot be combined with"
refused "incremental-basedir cannot be used with --snapshot-mode" \
        $KEEP --incremental-basedir=$topdir/base
refused "incremental-lsn cannot be used with --snapshot-mode" \
        $KEEP --incremental-lsn=1000
refused "incremental-force-scan cannot be used with --snapshot-mode" \
        $KEEP --incremental-force-scan
refused "page-tracking cannot be used with --snapshot-mode" \
        $KEEP --page-tracking
refused "no-lock cannot be used with --snapshot-mode" $KEEP --no-lock
refused "rsync cannot be used with --snapshot-mode" $KEEP --rsync
refused "tables cannot be used with --snapshot-mode" $KEEP --tables=test.t1
refused "tables-file cannot be used with --snapshot-mode" \
        $KEEP --tables-file=$topdir/tables
refused "tables-exclude cannot be used with --snapshot-mode" \
        $KEEP --tables-exclude=test.t1
refused "databases cannot be used with --snapshot-mode" \
        $KEEP --databases=test
refused "databases-file cannot be used with --snapshot-mode" \
        $KEEP --databases-file=$topdir/databases
refused "databases-exclude cannot be used with --snapshot-mode" \
        $KEEP --databases-exclude=test
refused "transition-key cannot be used with --snapshot-mode" \
        $KEEP --transition-key=secret
refused "generate-transition-key cannot be used with --snapshot-mode" \
        $KEEP --generate-transition-key
refused "requires --lock-ddl=ON" $KEEP --lock-ddl=OFF
refused "requires --lock-ddl=ON" $KEEP --lock-ddl=REDUCED
refused "requires --lock-ddl=ON" $KEEP --no-backup-locks

vlog "Command paths"
refused "snapshot-command must be an absolute path" \
        --snapshot-mode=keep --snapshot-command=snap_cmd
refused "snapshot-command: cannot find" \
        --snapshot-mode=keep --snapshot-command=$topdir/no_such_command
refused "is not a regular file" \
        --snapshot-mode=keep --snapshot-command=$topdir
cp $snap_cmd $topdir/not_executable
chmod 644 $topdir/not_executable
refused "is not executable by the current user" \
        --snapshot-mode=keep --snapshot-command=$topdir/not_executable
refused "snapshot-wait-command must be an absolute path" \
        $KEEP --snapshot-wait-command=wait_cmd

vlog "Command from a group writable config file"
cnf=$topdir/snapshot.cnf
cp $MYSQLD_VARDIR/my.cnf $cnf
cat >> $cnf <<EOF

[xtrabackup]
snapshot_command=$snap_cmd
EOF
chmod 660 $cnf

: > $topdir/refused.log
run_cmd_expect_failure $XB_BIN --defaults-file=$cnf --backup \
    --target-dir=$topdir/backup --snapshot-mode=keep \
    > $topdir/refused.log 2>&1
cat $topdir/refused.log
grep -q "snapshot-command is set in config file '$cnf', which is group or world writable" \
     $topdir/refused.log ||
    die "A command from a group writable config file was accepted"
