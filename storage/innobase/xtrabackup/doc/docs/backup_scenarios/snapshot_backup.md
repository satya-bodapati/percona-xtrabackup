# Snapshot Backup

A snapshot backup uses a storage snapshot of the data volume in place of the
copy of the data files. The time the backup spends against the running
server no longer depends on the size of the data: it is the time the storage
needs to take the snapshot, usually seconds.

*Percona XtraBackup* does not take the snapshot itself. It prepares the
server, tells an external party that it is ready, and waits for the snapshot
ID. That party is either a program you supply, or the process that started
*xtrabackup*. Then *xtrabackup* fixes the consistency point of the backup and
copies the redo log, the binary log and the metadata up to that point. These
files are small. Together they are called the *stash*.

The backup is the snapshot plus the stash. The snapshot holds the data; the
stash makes it consistent and gives it exact binary log and GTID coordinates.
Neither is a backup without the other.

## Requirements

* The storage takes atomic snapshots of a volume: LVM thin volumes, ZFS,
  Amazon EBS, Google Persistent Disk, Azure Disk, CSI volume snapshots.

* All InnoDB data files, the undo tablespaces, the doublewrite files and the
  MyRocks data directory are on the one volume that is snapshotted, under
  the data directory. Give the data directory a volume of its own:
  everything else on that volume is in the snapshot too.

* `innodb_doublewrite` is `ON`. A snapshot can catch a page half-written;
  the doublewrite files are what repairs it.

* All user tables use InnoDB or MyRocks.

* The stash is not written to the volume that is snapshotted. It is written
  after the snapshot is taken, so the snapshot never contains it, and it
  would be lost with the volume. Stream it to object storage, or write it to
  another volume. With a local `--target-dir`, *xtrabackup* refuses a
  directory on the same filesystem as the data directory. It cannot tell
  what a whole-disk snapshot covers: if your provider snapshots the entire
  disk, another partition of that disk is not a safe place either.

* The backup is taken with `--lock-ddl=ON`, the default. DDL is blocked from
  the start of the backup until the consistency point, which includes the
  wait for the snapshot. `--snapshot-timeout` bounds that wait.

Snapshot backups cannot be combined with incremental backups, partial
backups (`--tables`, `--databases` and the related options), `--no-lock`,
`--rsync`, or a transition key.

## Where the stash goes

There are two ways to store the stash. The snapshot is taken the same way
with both.

1. Upload it to object storage directly. *xtrabackup* streams the stash and
   *xbcloud* uploads it; nothing is written to a local disk. Use this for
   real backups.

    ```
    $ xtrabackup --backup --snapshot --snapshot-command=... \
        --stream=xbstream --target-dir=/tmp/pxb | xbcloud put ... backup1
    ```

2. Write it to a directory on a separate volume. This needs no object
   storage, which makes it the simple choice for local testing.

    ```
    $ xtrabackup --backup --snapshot --snapshot-command=... \
        --target-dir=/backups/backup1
    ```

    The directory must not be on the volume that is snapshotted; see
    Requirements. A stash that stays on the same machine or the same disk
    as the data is lost together with it, so for a real backup upload the
    directory to object storage afterwards, or use the first way.

The examples below use the first way.

## Taking a snapshot backup with a command

On a server you manage yourself, give *xtrabackup* a program that takes the
snapshot:

```
$ xtrabackup --backup --snapshot \
    --snapshot-command=/usr/local/bin/pxb-snap-zfs \
    --stream=xbstream --target-dir=/tmp/pxb | xbcloud put ... backup1
```

*xtrabackup* runs the program when it is ready, without arguments and
without a shell. The program gets this in its environment:

| Variable | Value |
| --- | --- |
| `PXB_BACKUP_ID` | UUID of the backup. Tag the snapshot with it |
| `PXB_DATADIR` | The data directory of the server |
| `PXB_SNAPSHOT_MODE` | `keep` |

The program takes the snapshot and exits with status 0 once the point in
time of the snapshot is fixed, not when the snapshot has finished uploading:
DDL is blocked on the server until the program returns. On its standard output it prints:

* any number of lines of the form `key=value`, which are stored with the
  backup, for example `provider=ebs` or `region=eu-west-1`;

* as the last line, the snapshot ID.

A snapshot ID is 1 to 255 characters from `A-Z a-z 0-9 . _ : / -`. A key is
up to 64 characters from `a-z 0-9 _` and a value up to 255 printable ASCII
characters; there can be up to 32 pairs. Any other output on standard
output fails the backup; write messages to standard error, which goes to the
*xtrabackup* log.

A non-zero exit status, or no answer within `--snapshot-timeout` seconds
(300 by default), fails the backup. On a timeout *xtrabackup* stops the
program and everything it started.

The program needs the privileges to take the snapshot; *xtrabackup* does
not, and does not need to run as root. The path must be absolute. If it
comes from an option file, that file must not be writable by group or
others. The path is never stored in the backup.

Reference programs for ZFS, LVM and Amazon EBS are in the
`storage/innobase/xtrabackup/contrib/snapshot` directory of the source
tree.

### When the backup is finished

*xtrabackup* exits with status 0 when the stash is completely written and
matches the snapshot that was reported to it. It does not wait for the
storage provider to finish the snapshot, and it does not check later that
the snapshot still exists. Some providers return a snapshot ID at once and
upload the data in the background; until that is done the snapshot cannot
be restored. Waiting for it, and keeping the snapshot, is up to whoever took
it: your program or a script around *xtrabackup*, or on Kubernetes the
operator. If the snapshot is not available at restore time, there is no
data directory to prepare, and the restore fails at that step.

Answer only when the point in time of the snapshot is fixed. On Amazon EBS
that is when the create call returns. On Google Persistent Disk it is when
the snapshot status reaches `UPLOADING`. A snapshot that is cut after
*xtrabackup* was told it was done is refused by `--prepare`.

## Taking a snapshot backup from a parent process

A process that starts *xtrabackup* itself, such as the sidecar of a
Kubernetes operator, can take the snapshot without a program in between.
It creates a socket pair, keeps one end and passes the other to
*xtrabackup*:

```
$ xtrabackup --backup --snapshot --snapshot-control-fd=3 \
    --stream=xbstream --target-dir=/tmp/pxb | xbcloud put ... backup1
```

Each side writes one line at a time:

| Direction | Line |
| --- | --- |
| xtrabackup to parent | `{"v":1,"state":"ready","backup_id":"<uuid>","mode":"keep","from_lsn":<n>,"timeout":<s>}` |
| parent to xtrabackup | zero or more `meta <key>=<value>` |
| parent to xtrabackup | `done <snapshot-id>` or `abort` |
| xtrabackup to parent | `{"v":1,"state":"finishing","snapshot_id":"..."}` |
| xtrabackup to parent | `{"v":1,"state":"done","backup_id":"...","snapshot_id":"...","lsn_end":<n>,"binlog_file":"...","binlog_pos":<n>,"gtid_executed":"..."}` or `{"v":1,"state":"failed","reason":"<code>","message":"..."}` |

If the parent closes the socket, sends anything else, or does not answer
within `--snapshot-timeout`, the backup fails and the lock is released. The
reason codes are `aborted`, `timeout`, `peer_lost`, `protocol`, `preflight`,
`redo_copy`, `server` and `io`.

## What the stash contains

The stash is an ordinary backup directory without the InnoDB data files and
the MyRocks data files. It has one more file, `xtrabackup_snapshot_info`:

```
version = 1
mode = keep
backup_uuid = 6f1c0e0e-5d1b-11f0-9c2a-0242ac110002
snapshot_id = snap-0f12e9a7c3d4
transport = command
from_lsn = 88120034411
lsn_end = 88120561230
ready_time = 2026-12-10T12:00:01Z
done_time = 2026-12-10T12:00:03Z
datadir = /var/lib/mysql/
meta.provider = ebs
meta.region = eu-west-1
```

`xtrabackup_info` is the last file written and also names the snapshot. A
stash without `xtrabackup_info` is incomplete and cannot be used.

*xtrabackup* does not delete snapshots. If a backup fails after the snapshot
was taken, the snapshot stays, and is yours to delete; it carries the
`PXB_BACKUP_ID` your program was given.

## Restoring a snapshot backup

1. Restore the snapshot to a new volume and mount it at a path that no
   server uses, for example `/var/lib/mysql-restore`. This is done with the
   tools of your storage; the snapshot ID is in `xtrabackup_snapshot_info`
   and `xtrabackup_info`. Do not restore over the data directory of a
   running server, and do not mount the new volume there yet: `--prepare`
   changes the directory it is given, and must never be pointed at a data
   directory that a server is using.

2. Put the stash in the directory `.pxb_stash` inside the restored data
   directory.

    ```
    $ mkdir /var/lib/mysql-restore/.pxb_stash
    $ xbcloud get ... backup1 | xbstream -x -C /var/lib/mysql-restore/.pxb_stash
    ```

    If the stash is a local directory, copy it:

    ```
    $ cp -a /backups/backup1/. /var/lib/mysql-restore/.pxb_stash/
    ```

    If the stash was taken with `--encrypt` or `--compress`, unpack it
    there before the next step; `--prepare` refuses a stash that still
    holds encrypted or compressed files.

    ```
    $ xtrabackup --decrypt=AES256 --encrypt-key=... --decompress \
        --remove-original --target-dir=/var/lib/mysql-restore/.pxb_stash
    ```

3. Prepare the restored data directory.

    ```
    $ xtrabackup --prepare --target-dir=/var/lib/mysql-restore
    ```

4. Put the prepared directory in place. If the server is to run at the
   path of an old data directory, stop that server, move the old data
   directory away or unmount its volume, and mount the restored volume at
   that path. Remove the old data only when the restored server is up.

    ```
    $ systemctl stop mysql
    $ umount /var/lib/mysql
    $ umount /var/lib/mysql-restore
    $ mount /dev/vg0/mysql_restored /var/lib/mysql
    ```

5. Start the server. There is no `--copy-back` step: the data is already in
   place.

On Kubernetes the new volume is a new PersistentVolumeClaim created from
the VolumeSnapshot, and steps 2 and 3 run in an init container of the new
pod. The path inside the container can be the usual one: what matters is
that the volume is a new one that no server uses.

`--prepare` first checks that the data directory and the stash belong
together, by comparing the redo log in the snapshot with the range of redo
in the stash. Then it removes from the data directory what must not be used
from the snapshot: its redo log, its binary logs and relay logs, temporary
files, `auto.cnf`, and on *Percona XtraDB Cluster* the files `grastate.dat`,
`gvwstate.dat` and `galera.cache`. It moves the stash into the data
directory, repairs pages that the snapshot caught half-written, applies the
redo log up to the consistency point and rolls back uncommitted
transactions, as for any backup. If `--prepare` is interrupted, run it
again.

Prepare does not run any program and reads no command from the backup.

For a server with encrypted tables or an encrypted redo log, `--prepare`
needs access to the same keyring that the running server used, given with
the usual keyring options. A transition key cannot be used. If `--prepare`
fails because the keyring is not available, run it again with the keyring.

The restored server has one binary log, the one in the stash, and starts at
the position recorded in `xtrabackup_binlog_info`. It gets a new
`server_uuid`.
