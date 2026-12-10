########################################################################
# Snapshot backups of a server with encrypted tables, redo, undo and binary
# log, with the keyring file component.
#
# The backup takes no transition key. --prepare is pointed at the keyring
# the server used: it needs it to read the redo of the stash and the
# tablespaces of the snapshot. The window check reads the encrypted redo of
# the snapshot without a key: it only needs the block headers.
########################################################################

# Sets innodb_redo_log_encrypt, innodb_undo_log_encrypt, binlog-encryption
KEYRING_TYPE="component"
. inc/keyring_common.sh
. inc/keyring_file.sh
. inc/snapshot_common.sh

configure_server_with_component
snapshot_init

$MYSQL $MYSQL_ARGS test <<EOF
CREATE TABLE t1 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k)) ENCRYPTION='Y';
CREATE TABLE t2 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k)) ENCRYPTION='Y';
CREATE TABLE open_trx (id INT PRIMARY KEY, c VARCHAR(20)) ENCRYPTION='Y';
INSERT INTO open_trx VALUES (1, 'committed');
ALTER INSTANCE ROTATE INNODB MASTER KEY;
EOF

# A transaction that stays open, uncommitted, across the whole backup
mkfifo $topdir/fifo
$MYSQL $MYSQL_ARGS test < $topdir/fifo &
open_trx_pid=$!
exec 3> $topdir/fifo
cat >&3 <<EOF
BEGIN;
INSERT INTO open_trx VALUES (2, 'uncommitted');
UPDATE open_trx SET c = 'changed' WHERE id = 1;
EOF

snapshot_start_load 4
sleep 3

snapshot_make_command $topdir/snap_cmd $topdir/snap 3
xtrabackup --backup --snapshot --snapshot-command=$topdir/snap_cmd \
           $SNAPSHOT_STREAM > $topdir/stash.xbstream
snapshot_extract_stash $topdir/stash.xbstream $topdir/stash

sleep 2
snapshot_stop_load

echo "ROLLBACK;" >&3
echo "exit" >&3
exec 3>&-
wait $open_trx_pid

[ ! -f $topdir/stash/xtrabackup_keys ] ||
    die "The stash has xtrabackup_keys although no transition key was used"

snapshot_record_source $topdir/stash test
rows_t1=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM t1" test`
stop_server

vlog "Without the keyring --prepare fails"
mkdir $topdir/snap/.pxb_stash
cp -a $topdir/stash/. $topdir/snap/.pxb_stash/
run_cmd_expect_failure $XB_BIN $XB_ARGS --prepare --target-dir=$topdir/snap
grep -q "failed to init keyring component" $OUTFILE ||
    die "--prepare did not fail for the missing keyring"

vlog "Run again with the keyring of the server, it works"
xtrabackup --prepare --target-dir=$topdir/snap \
    --xtrabackup-plugin-dir=${plugin_dir} ${keyring_args}

grep -q "Snapshot window check: redo copy starts at LSN .* the snapshot's redo ends at LSN [0-9]" $OUTFILE ||
    die "The window check did not find the end of the encrypted redo"
if grep -q "Could not find the end of the redo" $OUTFILE ; then
    die "The window check could not scan the encrypted redo"
fi

rm -rf "${MYSQLD_DATADIR:?}"
mv $topdir/snap $MYSQLD_DATADIR
start_server

open_rows=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT CONCAT(id, ':', c) FROM open_trx ORDER BY id" test`
[ "$open_rows" = "1:committed" ] ||
    die "open_trx has '$open_rows', expected only '1:committed'"

rows_restored=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM t1" test`
[ "$rows_restored" -lt "$rows_t1" ] ||
    die "No writes happened after the consistency point; the replay proves nothing"

encrypted=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM INFORMATION_SCHEMA.INNODB_TABLESPACES WHERE NAME LIKE 'test/%' AND ENCRYPTION = 'Y'"`
[ "$encrypted" = "3" ] || die "$encrypted of 3 tables are encrypted after the restore"

snapshot_replay_and_verify test

for t in t1 t2 ; do
    $MYSQL $MYSQL_ARGS -e "CHECK TABLE $t" test | grep -q "OK" ||
        die "CHECK TABLE $t failed"
done
