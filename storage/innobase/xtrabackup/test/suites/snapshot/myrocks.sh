########################################################################
# Snapshot backups with MyRocks: transactions that write to an InnoDB and
# a MyRocks table run during the backup. After the restore both engines
# are at the same point, the one recorded for the binary log.
#
# The RocksDB files of the restore are the checkpoint that xtrabackup
# creates before the hand-off and that the snapshot contains; the stash
# brings the WAL up to the consistency point.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

require_rocksdb

start_server
snapshot_init
init_rocksdb

$MYSQL $MYSQL_ARGS test <<EOF
CREATE TABLE inno_t (a INT PRIMARY KEY, b INT, c VARCHAR(200), KEY (b))
    ENGINE=InnoDB;
CREATE TABLE rocks_t (a INT PRIMARY KEY, b INT, c VARCHAR(200), KEY (b))
    ENGINE=ROCKSDB;
EOF

# Transactions that span both engines, until the stop file appears or the
# test is gone
function cross_engine_client()
{
    while [ ! -f $topdir/load_stop ] && kill -0 $$ 2>/dev/null ; do
        $MYSQL $MYSQL_ARGS test > /dev/null 2>&1 <<EOF
SET @a = FLOOR(RAND() * 100000), @b = FLOOR(RAND() * 1000), @c = UUID();
START TRANSACTION;
REPLACE INTO inno_t (a, b, c) VALUES (@a, @b, @c);
REPLACE INTO rocks_t (a, b, c) VALUES (@a, @b, @c);
COMMIT;
SET @a = FLOOR(RAND() * 100000), @b = FLOOR(RAND() * 1000), @c = UUID();
START TRANSACTION;
REPLACE INTO rocks_t (a, b, c) VALUES (@a, @b, @c);
REPLACE INTO inno_t (a, b, c) VALUES (@a, @b, @c);
COMMIT;
SET @b = FLOOR(RAND() * 1000);
START TRANSACTION;
DELETE FROM inno_t WHERE b = @b;
DELETE FROM rocks_t WHERE b = @b;
COMMIT;
EOF
    done
}

rm -f $topdir/load_stop
load_pids=""
for i in 1 2 3 4 ; do
    cross_engine_client &
    load_pids="$load_pids $!"
done
sleep 3

snapshot_make_command $topdir/snap_cmd $topdir/snap 3
xtrabackup --backup --snapshot --snapshot-command=$topdir/snap_cmd \
           $SNAPSHOT_STREAM > $topdir/stash.xbstream
snapshot_extract_stash $topdir/stash.xbstream $topdir/stash

sleep 2
touch $topdir/load_stop
for pid in $load_pids ; do
    wait $pid || true
done

vlog "The stash names the RocksDB checkpoint and holds only the WAL"
checkpoint=`get_field $topdir/stash/xtrabackup_snapshot_info rocksdb_checkpoint`
[[ "$checkpoint" == .xtrabackup_rocksdb_checkpoint_[0-9]* ]] ||
    die "xtrabackup_snapshot_info has rocksdb_checkpoint '$checkpoint'"
[ -d $topdir/snap/$checkpoint ] ||
    die "The snapshot does not contain the checkpoint $checkpoint"
ls $topdir/stash/.rocksdb/*.log > /dev/null ||
    die "The stash has no RocksDB WAL"
if ls $topdir/stash/.rocksdb/*.sst 2>/dev/null ; then
    die "The stash contains RocksDB data files"
fi
if ls -d $MYSQLD_DATADIR/.xtrabackup_rocksdb_checkpoint_* 2>/dev/null ; then
    die "The checkpoint was not removed from the server after the backup"
fi

snapshot_record_source $topdir/stash test
stop_server

# A checkpoint of some other backup must not survive the restore
mkdir $topdir/snap/.xtrabackup_rocksdb_checkpoint_1
touch $topdir/snap/.xtrabackup_rocksdb_checkpoint_1/000001.sst

snapshot_restore_keep $topdir/snap $topdir/stash

[ -d $topdir/snap/.rocksdb ] || die "The restore has no .rocksdb directory"
if ls -d $topdir/snap/.xtrabackup_rocksdb_checkpoint_* 2>/dev/null ; then
    die "A RocksDB checkpoint directory was left in the restore"
fi

rm -rf "${MYSQLD_DATADIR:?}"
mv $topdir/snap $MYSQLD_DATADIR
start_server

vlog "Both engines are at the same point"
inno_sum=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*), IFNULL(SUM(CRC32(CONCAT(a, b, c))), 0) FROM inno_t" test`
rocks_sum=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*), IFNULL(SUM(CRC32(CONCAT(a, b, c))), 0) FROM rocks_t" test`
vlog "inno_t: $inno_sum, rocks_t: $rocks_sum"
[ "$inno_sum" = "$rocks_sum" ] ||
    die "InnoDB and MyRocks differ after the restore"
[ "${inno_sum%%[[:space:]]*}" -gt 0 ] || die "The restored tables are empty"

snapshot_replay_and_verify test
