########################################################################
# Snapshot backups, keep mode, end to end with a simulated snapshot.
#
# Clients write while the backup runs. At the hand-off the snapshot command
# stops mysqld, copies the datadir and continues it: an atomic image taken
# with transactions in flight. The restore is that image plus the stash.
#
# Consistency is checked two ways:
#  - a transaction left open across the backup is not in the restore;
#  - the binary log of the source, replayed on the restored server from the
#    recorded position, gives the same tables as the source.
########################################################################

. inc/common.sh
. inc/snapshot_common.sh

start_server
snapshot_init

$MYSQL $MYSQL_ARGS test <<EOF
CREATE TABLE t1 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
CREATE TABLE t2 (id INT PRIMARY KEY AUTO_INCREMENT, k INT, c VARCHAR(200),
                 KEY (k));
CREATE TABLE open_trx (id INT PRIMARY KEY, c VARCHAR(20));
INSERT INTO open_trx VALUES (1, 'committed');
EOF

# A transaction that stays open, uncommitted, across the whole backup.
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

# Let the load build up some data and dirty pages
sleep 3

# The command waits 3 seconds after the copy: clients keep writing between
# the snapshot and the consistency point, so that the restore depends on
# the redo copied after the snapshot.
snapshot_make_command $topdir/snap_cmd $topdir/snap 3

xtrabackup --backup --snapshot \
           --snapshot-command=$topdir/snap_cmd $SNAPSHOT_STREAM \
           > $topdir/stash.xbstream
snapshot_extract_stash $topdir/stash.xbstream $topdir/stash

grep -q "Snapshot hand-off: snapshot 'sim-[0-9a-f-]*' accepted" $OUTFILE ||
    die "The snapshot ID printed by the command was not accepted"

# The log says at the start what kind of backup this is, and at the end
# where the data files are
grep -q "Snapshot backup: the data files are not copied" $OUTFILE ||
    die "The log does not announce a snapshot backup"
grep -q "Snapshot backup: the data files are in snapshot 'sim-[0-9a-f-]*'" \
     $OUTFILE || die "The log does not name the snapshot at the end"

sleep 2
snapshot_stop_load

# Roll back the open transaction
echo "ROLLBACK;" >&3
echo "exit" >&3
exec 3>&-
wait $open_trx_pid

[ -f $topdir/stash/xtrabackup_info ] || die "The stash has no xtrabackup_info"
ls $topdir/stash/test/*.ibd 2>/dev/null &&
    die "The stash contains InnoDB data files"
[ ! -f $topdir/stash/ibdata1 ] || die "The stash contains ibdata1"

# State of the source, and its binary log from the recorded position on
$MYSQL $MYSQL_ARGS -e "FLUSH BINARY LOGS"
record_db_state test
rows_t1=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM t1" test`
vlog "Source: t1 has $rows_t1 rows"

binlog_file=`awk '{print $1}' $topdir/stash/xtrabackup_binlog_info`
binlog_pos=`awk '{print $2}' $topdir/stash/xtrabackup_binlog_info`
vlog "Recorded position: $binlog_file:$binlog_pos"

mkdir $topdir/source_binlog
binlogs=""
for f in `ls $MYSQLD_DATADIR/mysql-bin.[0-9]* | sort` ; do
    if [[ `basename $f` > $binlog_file || `basename $f` == $binlog_file ]] ; then
        cp $f $topdir/source_binlog/
        binlogs="$binlogs $topdir/source_binlog/`basename $f`"
    fi
done

stop_server

vlog "Restoring the snapshot and the stash"
snapshot_restore_keep $topdir/snap $topdir/stash

grep -q "Snapshot window check: redo copy starts at LSN" $OUTFILE ||
    die "--prepare did not run the window check"
[ ! -d $topdir/snap/.pxb_stash ] || die "The stash directory was not removed"
[ -f $topdir/snap/xtrabackup_snapshot_info ] ||
    die "xtrabackup_snapshot_info was not kept as a record"
if ls $topdir/snap/#ib_*.dblwr 2>/dev/null ; then
    die "Doublewrite files of the snapshot were not removed after --prepare"
fi
[ ! -f $topdir/snap/auto.cnf ] || die "auto.cnf of the snapshot was kept"
[ "`ls $topdir/snap/mysql-bin.[0-9]* | wc -l`" = "1" ] ||
    die "The restore does not have exactly the binary log of the stash"
[ "`get_field $topdir/snap/xtrabackup_checkpoints backup_type`" = "full-prepared" ] ||
    die "The restore is not marked as prepared"

rm -rf "${MYSQLD_DATADIR:?}"
mv $topdir/snap $MYSQLD_DATADIR
start_server

vlog "The open transaction must have been rolled back"
open_rows=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT CONCAT(id, ':', c) FROM open_trx ORDER BY id" test`
[ "$open_rows" = "1:committed" ] ||
    die "open_trx has '$open_rows', expected only '1:committed'"

rows_restored=`$MYSQL $MYSQL_ARGS -Ns -e "SELECT COUNT(*) FROM t1" test`
vlog "Restored: t1 has $rows_restored rows before the binary log replay"
[ "$rows_restored" -lt "$rows_t1" ] ||
    die "No writes happened after the consistency point; the replay proves nothing"

vlog "Replaying the source binary log from $binlog_file:$binlog_pos"
run_cmd mysqlbinlog --start-position=$binlog_pos $binlogs \
    > $topdir/replay.sql
run_cmd $MYSQL $MYSQL_ARGS < $topdir/replay.sql

for t in t1 t2 ; do
    $MYSQL $MYSQL_ARGS -e "CHECK TABLE $t" test | grep -q "OK" ||
        die "CHECK TABLE $t failed"
done

vlog "The restored server must now hold the same rows as the source"
verify_db_state test
