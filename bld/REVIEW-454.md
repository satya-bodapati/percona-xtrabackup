# Review: percona/pxb-docs PR 454 (PXB-3144, "How XtraBackup works", 8.4)

One commit, 352d89d0, by patrickbirch. Main page reviewed:
`how-xtrabackup-works-explanation.md` (plus `-how-to.md`, `-reference.md`).
Every statement below was checked in the PXB 8.4 source. The text in
part A is written to be pasted into the docs: no code references in it.
The code references are in part C, for reviewers only.

NOT posted anywhere. Draft for Satya.

---

## Summary

The PR has the right material but explains it as a list of questions
("What lock postures...", "When does PXB skip...") that mixes all phases
and options. A reader cannot follow one backup from start to end. Some
statements are wrong (locks, FTWRL, incremental prepare).

Suggestion: one section per phase, each telling the story in order, each
with its animated diagram:

1. How a full backup works
2. How prepare works
3. How an incremental backup works
4. How an incremental backup is prepared
5. How copy-back works

Reduced lock (`--lock-ddl=REDUCED`) and `--page-tracking` get one
paragraph each with a link to their own pages, where their diagrams go.

---

## A. Proposed text

### 1. How a full backup works

![How a full backup works](_static/xtrabackup-backup.gif)

The server keeps running and writing during a backup. XtraBackup does not
stop InnoDB writes to get a consistent copy. It copies the InnoDB data
files as they are, and at the same time it copies the InnoDB redo log,
which records every change made while the files are being copied. The
copied files are therefore not consistent on their own; the prepare step
later uses the copied redo to bring every page to the same point in time.

**Blocking DDL.** XtraBackup first connects to the server, checks that the
server version is supported, and takes a backup lock: `LOCK INSTANCE FOR
BACKUP` on MySQL, `LOCK TABLES FOR BACKUP` on Percona Server for MySQL.
The lock blocks DDL (`CREATE`, `ALTER`, `DROP`, `RENAME`, `TRUNCATE`) so
that no table file is created, renamed or removed while files are copied.
Inserts, updates and deletes continue. This is the default,
`--lock-ddl=ON`; the lock is held until the end of the backup.

**Copying the redo log that is not yet checkpointed.** Before any data file
is copied, XtraBackup reads the server's redo log from the last checkpoint
to the current end of the log and writes it to `xtrabackup_logfile` in the
backup directory. Changes made after the last checkpoint may not be in the
data files yet; they exist only in the redo log, so this part of the log
must be in the backup. When this first copy has caught up, a background
redo thread takes over and keeps copying new redo, by default every
second, until the end of the backup. The server reuses redo space once it
is no longer needed for its own recovery, so the redo thread must keep up
with the server's write rate; with `--register-redo-log-consumer` the
server waits for XtraBackup instead of overwriting redo it has not read.

**Copying the InnoDB files.** Copy threads (`--parallel`, default 1) copy
the system tablespace (`ibdata1`), the undo tablespaces and every `.ibd`
file. The server changes pages while they are read, so the copied pages
come from different moments, and a page can be read while it is half
written; XtraBackup checks each page and reads it again if it is
inconsistent. Mixed page versions are expected: the copied redo covers
every change made during the copy.

**Copying the non-InnoDB tables.** MyISAM, CSV, Archive and Merge tables
have no redo log, so they must not change while they are copied. With
Percona Server, `LOCK TABLES FOR BACKUP` already blocks writes to them.
With MySQL, `LOCK INSTANCE FOR BACKUP` does not, so when the server has
MyISAM tables XtraBackup takes `FLUSH TABLES WITH READ LOCK` at this point,
which blocks all writes, InnoDB included, until the end of the backup.
XtraBackup then copies the non-InnoDB files (`.MYD`, `.MYI`, `.CSV`,
`.CSM`, `.ARZ`, `.ARM`, `.MRG`, `.sdi` and others).

MyRocks tables (Percona Server) are copied through RocksDB checkpoints: the
server creates a checkpoint directory of hard links to the RocksDB data
files, and XtraBackup copies it. If copying took longer than
`--rocksdb-checkpoint-max-age`, XtraBackup creates a new checkpoint and
copies only the files it does not have yet, up to
`--rocksdb-checkpoint-max-count` times. A final checkpoint is created
before the consistency point below; its write-ahead log files are copied at
that point and its remaining data files after the locks are released.

**The consistency point.** XtraBackup runs `FLUSH NO_WRITE_TO_BINLOG BINARY
LOGS` and then reads `performance_schema.log_status`. The server returns,
as one consistent snapshot, the binary log file and position, the executed
GTID set, the InnoDB LSN and checkpoint LSN, the positions of each
replication channel and the RocksDB write-ahead log state. This is the
moment the backup represents after prepare. XtraBackup copies the last
binary log up to that position, then writes:

- `xtrabackup_binlog_info`: binary log file and position, and the GTID set
  when `gtid_mode=ON`, all taken from `log_status`;
- `xtrabackup_slave_info`, with `--slave-info`: the replication source
  coordinates of this replica;
- `xtrabackup_galera_info`, with `--galera-info`.

**Finishing.** The redo thread copies redo up to the LSN returned by
`log_status` and stops. XtraBackup writes `xtrabackup_checkpoints`:
`backup_type = full-backuped`, `from_lsn = 0`, `to_lsn` (the checkpoint
LSN at the consistency point) and `last_lsn` (the LSN where the redo copy
stopped). Then it releases the locks, copies the buffer pool dump if
there is one, and writes `backup-my.cnf` (the InnoDB settings of this
server, which prepare uses instead of a `my.cnf`) and `xtrabackup_info`
(a summary: tool and server versions, times, binary log position, LSNs).

With `--lock-ddl=REDUCED`, the backup lock is taken only after the InnoDB
files are copied, so DDL can run during most of the backup. XtraBackup
follows DDL in the redo log and copies again, or marks for prepare, the
tables changed by it. See [Reduced backup lock time](reduction-in-locks.md).

### 2. How prepare works

![How prepare works](_static/xtrabackup-prepare.gif)

A backup cannot be used as it is: its pages come from different moments
and the changes made during the copy are only in `xtrabackup_logfile`.
`xtrabackup --prepare --target-dir=<backup>` makes it consistent by running
InnoDB crash recovery on the backup directory. The server is not involved:
XtraBackup contains InnoDB and runs the recovery itself.

**Reading the backup's own settings.** Prepare does not read the server's
`my.cnf`. It reads `backup-my.cnf`, written by the backup, which has the
InnoDB settings of the server the backup came from: page size, system
tablespace layout, undo tablespaces, checksum algorithm and encryption
settings. It then reads `xtrabackup_checkpoints`. `backup_type =
full-backuped` means the backup has not been prepared yet; `log-applied`
means it was prepared with `--apply-redo-only`; `full-prepared` means it is
already prepared. For an encrypted backup, the keyring is loaded so the
tablespace keys can be read.

**Turning the copied redo into a redo log.** XtraBackup renames
`xtrabackup_logfile` to `#innodb_redo/#ib_redo0`, so that InnoDB finds it
as its own redo log, and starts InnoDB on the backup directory.

**Memory.** Prepare uses an InnoDB buffer pool whose size is set by
`--use-memory` (default 100 MB). The buffer pool holds both the pages being
changed and the parsed redo records waiting to be applied, so its size
decides how much redo can be applied in one batch. A larger value means
fewer batches and fewer page reads; `--use-free-memory-pct` sizes it from
the free memory of the host instead (see
[Smart memory estimation](smart-memory-estimation.md)).

**Parsing the redo.** Recovery reads the redo log from the checkpoint at
which the backup started copying it, in chunks of 64 KB. It parses each
record and stores it in a hash table, grouped by the page it changes. When
the records fill the memory available to them, or the end of the redo is
reached, recovery applies what it has collected (a batch) and then
continues parsing.

**Applying a batch.** For every page in the hash table, recovery checks
whether the page is already in the buffer pool. If it is, the records are
applied at once. If it is not, an asynchronous read is issued for it (and
for the pages next to it that also have records). The read I/O threads,
`--innodb-read-io-threads` (default 4, up to 64), read these pages from
the data files and apply the records to each page as soon as it is read,
so many pages are read and changed in parallel. A record is applied only
if its LSN is newer than or equal to the LSN stored on the page; older
records are skipped, because the page was copied after that change was
made. Each changed page gets the LSN of the last record applied. When all
pages of the batch are done, the changed pages are written to disk, the
buffer pool and the hash table are emptied, and parsing continues.

**End of roll forward.** After the last record, which is at the LSN
reported by `log_status` during the backup, every page is at the same
point in time. All changed pages are written to disk before anything else
happens. With `--apply-redo-only` prepare stops here.

**Roll back.** The redo also contained changes of transactions that had not
committed at the moment of `log_status`, so those changes are now in the
pages. XtraBackup replaces the copied redo log with new, empty redo files
(the rollback writes redo like a running server) and starts InnoDB as on a
server restart. InnoDB reads the undo log headers to find the transactions
that were active, and a background thread rolls them back using their undo
records. To roll back a row, InnoDB needs the table definition. XtraBackup
reads the SDI of `mysql.ibd` once, to learn which tablespace holds which
table, and then loads each table that has to be rolled back from the SDI
in that table's own `.ibd` file. Transactions in XA PREPARED state are
kept, unless `--rollback-prepared-trx` is used.

**Finishing.** InnoDB shuts down and writes all changed pages. The redo
file is renamed back to `xtrabackup_logfile` and marked as applied, so a
second `--prepare` does not apply it again. `xtrabackup_checkpoints` is
rewritten with `backup_type = full-prepared` (or `log-applied` with
`--apply-redo-only`). A `full-prepared` backup can be restored.

`--apply-redo-only` is needed only when incremental backups will be
applied on top (section 4). `--apply-log-only` is an old name of the same
option.

### 3. How an incremental backup works

![How an incremental backup works](_static/xtrabackup-incremental-backup.gif)

Every InnoDB page stores the LSN of its last change. An incremental backup
copies only the pages changed since an earlier backup, which it finds by
comparing these LSNs.

**Where to start.** The incremental needs the LSN where the earlier backup
ended. With `--incremental-basedir`, XtraBackup reads `to_lsn` from the
earlier backup's `xtrabackup_checkpoints`; with `--incremental-lsn` it is
given directly. This is the incremental's `from_lsn`.

**Same flow as a full backup.** The lock, the redo copy, the non-InnoDB
files, the binary log and `log_status` work as in a full backup. The
incremental has its own `xtrabackup_logfile` with the redo written during
it.

**Changed pages only.** The copy threads read every page of every InnoDB
file and keep a page only if its LSN is greater than or equal to
`from_lsn`. The incremental therefore reads as much as a full backup but
writes only the changed pages. For each InnoDB file it writes two files:

- `<table>.delta`: the changed pages, each with its page number, in blocks
  of a header page (the list of page numbers) followed by the pages;
- `<table>.meta`: page size, compressed page size, tablespace id and flags,
  so that prepare can create the tablespace if it is new.

Non-InnoDB files and MyRocks files are copied in full every time.
`xtrabackup_checkpoints` has `backup_type = incremental` and the
`from_lsn` used.

With `--page-tracking`, the server records which pages change, and
XtraBackup asks it for the pages changed since `from_lsn` and reads only
those, instead of reading every page. See
[Take an incremental backup using page tracking](page-tracking.md).

### 4. How an incremental backup is prepared

![How an incremental backup is prepared](_static/xtrabackup-incremental-prepare.gif)

An incremental backup is applied onto its full backup, which becomes the
restorable result. The incrementals must be applied in the order they were
taken, and rollback must run only once, at the very end: rolling back in
the middle would undo transactions that commit in a later incremental.

**Prepare the full backup without rollback.**
`xtrabackup --prepare --apply-redo-only --target-dir=full` applies the
full backup's redo and stops (`log-applied`).

**Apply each incremental.** For every incremental except the last:
`xtrabackup --prepare --apply-redo-only --target-dir=full
--incremental-dir=incN`. XtraBackup checks that the full backup is
`log-applied` and that its `to_lsn` equals the incremental's `from_lsn`;
otherwise the chain is broken (wrong order or a missing incremental) and
prepare stops with an error. It then:

1. writes every page of every `.delta` file into the full backup at its
   page number (in parallel with `--parallel`), creating tablespaces that
   are new and removing those dropped since the earlier backup;
2. applies the incremental's redo, as in section 2, without rollback;
3. replaces the non-InnoDB files and the backup metadata files in the full
   backup with the ones from the incremental;
4. moves `to_lsn` and `last_lsn` of the full backup forward to the
   incremental's.

**The last incremental.** Run the same command without `--apply-redo-only`.
After the deltas and the redo, prepare rolls back the transactions that
were not committed, as in section 2. The full backup directory is now
`full-prepared`. The incremental directories are no longer needed.

### 5. How copy-back works

![How copy-back works](_static/xtrabackup-copy-back.gif)

`xtrabackup --copy-back` copies a prepared backup into the server's data
directory; `--move-back` moves the files instead. The server must be
stopped. XtraBackup reads the target paths (`datadir`,
`innodb_data_home_dir`, `innodb_undo_directory`, `innodb_log_group_home_dir`)
from the configuration file. The data directory must be empty unless
`--force-non-empty-directories` is used.

Files are copied in this order: the undo tablespaces, then the
`#innodb_redo` directory is created, then the system tablespace, then the
binary log and its index file; then the remaining files are copied in
parallel by `--parallel` threads; then the buffer pool dump and the
MyRocks files. Compressed or encrypted files are not copied:
run `--decompress` or `--decrypt` first. The copied files belong to the
user who ran XtraBackup; change their owner (for example to `mysql`)
before starting the server.

---

## B. What is wrong or missing in the PR

1. **"PXB skips backup locks only when every table uses InnoDB"**
   (explanation and reference). With the default `--lock-ddl=ON` the
   backup lock is always taken, at the start. The "only if there are
   MyISAM tables" rule is for `--lock-ddl=OFF`. The `general_log` example
   is also wrong: the check counts only MyISAM and RocksDB tables, and
   `general_log` is a CSV table.
2. **FTWRL on MySQL.** The PR says FTWRL is a fallback "when backup locks
   are unavailable". In 8.4 the real rule: on MySQL (not Percona Server),
   when the server has MyISAM tables, XtraBackup takes
   `FLUSH TABLES WITH READ LOCK` before copying the non-InnoDB files, in
   addition to `LOCK INSTANCE FOR BACKUP`, and holds it to the end. All
   writes stop for that time. Also with `--slave-info` on a replica not
   using GTID auto-position. This is the biggest difference between MySQL
   and Percona Server for users and should be stated clearly.
3. **When the lock is taken before non-InnoDB files** is not explained;
   the PR lists phases with "backup lock" in every row and never says
   why the non-InnoDB files need it.
4. **Redo at start.** The PR says the redo thread copies "from that
   checkpoint LSN". It does not say that the redo not yet checkpointed is
   copied first, before any data file, and why.
5. **`log_status` and the info files.** The PR mentions `log_status` but
   not that the binary log position, GTID set and replica positions in
   `xtrabackup_binlog_info` / `xtrabackup_slave_info` all come from it, as
   one snapshot, and that this is the point the backup represents.
   `xtrabackup_checkpoints` fields are described but not when it is
   written.
6. **MyRocks.** The PR only says MyRocks is always copied in full. The
   checkpoint mechanism (repeated checkpoints with
   `--rocksdb-checkpoint-max-age` / `-max-count`, WAL at the consistency
   point) is missing.
7. **Image `xtrabackup-process.png`**: no lock step, and data copy and
   redo copy end together at "final sync". In fact the InnoDB copy ends
   first, the non-InnoDB files follow, and redo is copied until the
   `log_status` LSN. Replace with the five diagrams.
8. **Prepare.** The PR describes roll forward and roll back in general
   terms. Missing: that prepare reads `backup-my.cnf` and the backup state
   from `xtrabackup_checkpoints` first; the rename of `xtrabackup_logfile`;
   how redo is parsed and applied in batches and what `--use-memory`
   controls; that the read I/O threads read and change pages in parallel
   (`--innodb-read-io-threads`); that all pages are written to disk before
   rollback; that new redo files are created for the rollback; where the
   table definitions come from (the PR says SDI "inside each tablespace";
   `mysql.ibd` SDI is also read, to map tables to tablespaces); XA
   PREPARED; and the final state written to `xtrabackup_checkpoints`.
9. **Incremental backup.** "Copies pages whose LSN is newer than the
   previous backup `to_lsn`": the rule is greater than or equal. Not said:
   every page is still read unless `--page-tracking` is used, and what
   `.delta`/`.meta` contain.
10. **Incremental prepare** is one sentence. Missing: `--apply-redo-only`
    on every step except the last, why, the order check, and that
    non-InnoDB files come from the last incremental.
11. **`--register-redo-log-consumer`**: "the server can pause writes
    briefly when the consumer advances". The server waits when XtraBackup
    falls behind (it cannot reuse redo XtraBackup has not read), not when
    it advances.
12. **Copy-back order**: `#innodb_redo` is created before the system
    tablespace, the buffer pool dump is copied after the parallel part.
13. **"Final sync"** is not a term users can find in the code or the
    log. Use the real steps (binary log flush, `log_status`, redo stop).
14. **`--parallel` for delta apply "from 8.4.0-3"**: could not confirm the
    version from code; please check the release notes.

---

## C. Code references (for reviewers, not for the docs)

Paths: `storage/innobase/xtrabackup/src/` unless noted. xb = xtrabackup.cc,
bm = backup_mysql.cc, bc = backup_copy.cc, rl = redo_log.cc.
More in `bld/diagram/NOTES.md`.

| Statement | Code |
|---|---|
| ON: lock in xb_init, before copying | xb:8109-8112 |
| LTFB on Percona Server, LIFB on MySQL | bm:893-915, bm:355 |
| Redo from last checkpoint, catch-up in main thread before data copy, then thread | rl:1022-1073; order xb:4809-4880 |
| Copy interval 1 s | xb:285, rl:1197-1229 |
| Torn page re-read (10 tries) | fil_cur.cc:300-376 |
| `lock_tables_maybe` before non-InnoDB copy | bc:1530-1534 |
| FTWRL on MySQL if MyISAM/RocksDB tables, or `--slave-info` without auto-position | bm:984-1003 (`have_backup_locks` false on MySQL, ON sets `instance_locked` not `tables_locked`), bm:574-579 |
| Non-InnoDB extensions | bc:325-326 |
| RocksDB checkpoints, max-age loop, final checkpoint | bc:1550-1578, bc:1643-1647, bc:1742-1746 |
| FLUSH BINARY LOGS, log_status, binlog copy, slave_info, binlog_info | bc:1599-1656 |
| binlog_info content (file, pos, GTID if gtid_mode=ON) | bm:1608-1640 |
| slave_info from log_status channels | bm:1199-1260 |
| Redo stop at log_status LSN; to_lsn / last_lsn | xb:4943-4971 |
| Unlock, buffer pool dump, final RocksDB, backup-my.cnf, xtrabackup_info | bc:1711-1770 |
| Prepare: 64 KB scan, hash, batches, `start_lsn >= page_lsn` | log0recv.cc:4175-4196, 2734-2800, 3068 |
| Prepare reads backup-my.cnf as its config | xb:8488-8495 (`load_defaults`), bm `write_backup_config_file` |
| Backup state check (full-backuped / log-applied / full-prepared) | xb:7328-7348 |
| xtrabackup_logfile -> #innodb_redo/#ib_redo0, renamed back + creator cleared at end | xb:5123-5135, 5318-5323, 6211-6275, 5188-5197 |
| --use-memory default 100 MB, --use-free-memory-pct | xb:171, 936-943, 2395-2420 |
| Read I/O threads default 4 (4..64), apply on read completion | xb:320, 1713-1716; buf0buf.cc:5903-5906 |
| All pages flushed after the last batch, before rollback | srv0start.cc:2215-2217 (`buf_flush_sync_all_buf_pools`) |
| mysql.ibd SDI -> table id to space map; table loaded from own .ibd SDI on open | xb:2848-2853, xb_dict.cc:271-300, dict0dd.cc:1814 |
| New redo files for rollback | srv0start.cc:2287-2293 |
| Dictionary from mysql.ibd SDI, tables from own .ibd SDI | xb:2852, xb_dict.cc:835-850, xb_dict.cc:225-260 |
| XA PREPARED kept | trx0roll.cc:712-716 |
| `--apply-log-only` alias | xb:919-928 |
| Incremental: from_lsn, `>=` filter, .delta/.meta | xb:8737-8757, write_filt.cc:86-179 |
| Incremental prepare checks | xb:7335-7363 |
| Delta apply, dropped tables | xb:5841-5990, xb:7535-7540 |
| Non-InnoDB + metadata from incremental | bc:1940-2010, bc:2118-2140, xb:7820 |
| Copy-back order | bc:2408-2575 |

---

## D. Proposed PR comment (post only if Satya says so)

> Thanks Patrick. I checked the page against the 8.4 code.
>
> 1. Structure: could we tell the story per phase, in order: full backup,
>    prepare, incremental backup, incremental prepare, copy-back? Each
>    section gets an animated diagram (attached). Reduced lock and page
>    tracking get a short paragraph each with a link to their own pages.
> 2. Corrections: backup locks are always taken with the default
>    `--lock-ddl=ON`; on MySQL with MyISAM tables PXB also takes FTWRL
>    before copying non-InnoDB files; incremental prepare needs
>    `--apply-redo-only` on every step but the last. Proposed text for all
>    five sections is in the notes.
