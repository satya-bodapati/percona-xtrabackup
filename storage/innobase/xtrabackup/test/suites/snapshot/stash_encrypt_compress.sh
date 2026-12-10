########################################################################
# Snapshot backups whose stash stream is encrypted or compressed.
#
# --prepare refuses a stash that still holds encrypted or compressed
# files, before it changes the data directory. After --decrypt or
# --decompress on the stash the restore works.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

encrypt_key="percona_xtrabackup_is_awesome___"

start_server
snapshot_init

$MYSQL $MYSQL_ARGS test <<EOF
CREATE TABLE t1 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
CREATE TABLE t2 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
EOF

# Take a snapshot backup under load, restore it and compare with the source.
# $1 - name of the case
# $2 - options of the backup
# $3 - options that unpack the stash
function test_do()
{
    local name=$1
    local backup_options=$2
    local unpack_options=$3
    local snap=$topdir/snap_$name
    local stash=$topdir/stash_$name

    vlog "===> $name: $backup_options"

    snapshot_start_load 2
    sleep 2

    snapshot_make_command $topdir/snap_cmd $snap 2
    xtrabackup --backup --snapshot --snapshot-command=$topdir/snap_cmd \
               $backup_options $SNAPSHOT_STREAM > $topdir/stash_$name.xbstream
    snapshot_extract_stash $topdir/stash_$name.xbstream $stash

    sleep 1
    snapshot_stop_load

    # The recorded position is in a file of the stash: read it from an
    # unpacked copy
    cp -a $stash ${stash}_plain
    xtrabackup $unpack_options --remove-original --target-dir=${stash}_plain
    snapshot_record_source ${stash}_plain test
    stop_server

    vlog "The stash as it was streamed is refused, and nothing is changed"
    mkdir $snap/.pxb_stash
    cp -a $stash/. $snap/.pxb_stash/
    run_cmd_expect_failure $XB_BIN $XB_ARGS --prepare --target-dir=$snap
    grep -q "The stash holds the compressed or encrypted file" $OUTFILE ||
        die "--prepare did not refuse the stash"
    [ -d "$snap/#innodb_redo" ] ||
        die "The redo of the snapshot was deleted although the stash was refused"
    [ -f $snap/auto.cnf ] ||
        die "auto.cnf was deleted although the stash was refused"

    vlog "Unpacked in place, it is accepted"
    xtrabackup $unpack_options --remove-original --target-dir=$snap/.pxb_stash
    xtrabackup --prepare --target-dir=$snap

    rm -rf "${MYSQLD_DATADIR:?}"
    mv $snap $MYSQLD_DATADIR
    start_server

    snapshot_replay_and_verify test
}

test_do encrypt "--encrypt=AES256 --encrypt-key=$encrypt_key" \
        "--decrypt=AES256 --encrypt-key=$encrypt_key"

if which zstd > /dev/null 2>&1 ; then
    test_do compress "--compress=zstd" "--decompress"
    test_do both "--compress=zstd --encrypt=AES256 --encrypt-key=$encrypt_key" \
            "--decompress --decrypt=AES256 --encrypt-key=$encrypt_key"
else
    vlog "zstd is not installed: the compressed cases are skipped"
fi
