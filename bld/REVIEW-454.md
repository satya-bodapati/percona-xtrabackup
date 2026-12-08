# Review: percona/pxb-docs PR 454 (PXB-3144, "How XtraBackup works", 8.4)

One commit, 352d89d0, by patrickbirch. Main pages:
`how-xtrabackup-works-explanation.md`, `-how-to.md`, `-reference.md`.
Facts checked against the PXB 8.4 source (this worktree). File:line refs are
in `storage/innobase/xtrabackup/src/` (xb = xtrabackup.cc, bm =
backup_mysql.cc, bc = backup_copy.cc) and in `bld/diagram/NOTES.md`.

NOT posted anywhere. Draft for Satya.

---

## 1. Main suggestion: one section per phase

The explanation page mixes everything into "backup phase" with lock modes,
redo consumer, FTWRL, incrementals and binlog as sub-questions. Readers who
want "what happens in a prepare" or "how does an incremental work" have to
read all of it. Proposed outline (each section gets its GIF):

1. **How a full backup works** (`xtrabackup-backup.gif`)
2. **How prepare works** (`xtrabackup-prepare.gif`)
3. **How an incremental backup works** (`xtrabackup-incremental-backup.gif`)
4. **How an incremental backup is prepared** (`xtrabackup-incremental-prepare.gif`)
5. **How copy-back works** (`xtrabackup-copy-back.gif`)

Move out of this page (link instead):
- `--lock-ddl=REDUCED` details → `reduction-in-locks.md` (reduced-lock GIFs there).
- `--page-tracking` → `page-tracking.md` (page-tracking GIF there).
- `--register-redo-log-consumer`, FTWRL, streaming/xbcloud → a short
  "Options that change the backup" list with links.

Draft content per section (only code-verified facts):

### 1. How a full backup works (`--lock-ddl=ON`, the default)
1. Connect, read server variables, check the server version.
2. Take the backup lock right away: `LOCK TABLES FOR BACKUP` on Percona
   Server, `LOCK INSTANCE FOR BACKUP` on MySQL (xb:8109, bm:893-915). DDL is
   blocked from here to the end; DML keeps running.
3. Start copying redo from the server's latest checkpoint LSN into
   `xtrabackup_logfile`. The first catch-up copy runs in the main thread,
   then a redo copier thread keeps reading every `--log-copy-interval`
   (1 s). A second thread tries the server's redo log archiving and
   otherwise reads the redo files (rl:57-90, 1046-1073, 642-827).
4. `--parallel` threads (default 1) copy `ibdata1`, undo tablespaces and
   `.ibd` files. Pages are copied at different moments, so they carry
   different LSNs; the copied redo is what later makes them consistent.
5. The same threads copy non-InnoDB files (`.MYD .MYI .MAD .MAI .MRG .ARM
   .ARZ .CSM .CSV .opt .sdi`) (bc:325, bc:1537).
6. `FLUSH NO_WRITE_TO_BINLOG BINARY LOGS`, then
   `SELECT ... FROM performance_schema.log_status`: binlog file and
   position, GTID set, current LSN, checkpoint LSN (bc:1600-1602). Copy the
   current binlog file, write `xtrabackup_binlog_info` (bc:1639-1656).
7. Redo copying stops at the `log_status` LSN (xb:4943).
8. Write `xtrabackup_checkpoints` (`to_lsn` = checkpoint LSN from
   log_status, `last_lsn` = where redo stopped), `xtrabackup_info`,
   `backup-my.cnf`, `xtrabackup_tablespaces`; unlock (bc:1715, xb:4968).

### 2. How prepare works
1. Check the backup state in `xtrabackup_checkpoints` (xb:7335).
2. `xtrabackup_logfile` becomes the redo log (`#innodb_redo/#ib_redo0`).
3. Roll forward = InnoDB crash recovery: read redo in 64 KB chunks, group
   records per page in a hash table, read the pages, apply a record only if
   its LSN is >= the page LSN, flush. Repeats in batches when memory
   (`--use-memory`) fills. Every page ends at `last_lsn`.
4. InnoDB starts: new redo files are created, undo headers are read, table
   definitions come from the SDI in `mysql.ibd`.
5. Roll back transactions that were not committed at backup end. XA
   PREPARED transactions are kept unless `--rollback-prepared-trx`.
6. Shut down; `backup_type = full-prepared`.
- `--apply-redo-only` stops after step 3 (`log-applied`). Needed only
  for incremental chains (section 4). `--apply-log-only` is a deprecated
  alias (xb:919-928).

### 3. How an incremental backup works
1. `from_lsn` = the base backup's `to_lsn` (`--incremental-basedir`), or
   `--incremental-lsn` (xb:8737-8757).
2. Lock, redo copy, non-InnoDB files, binlog, `log_status`: the same as a
   full backup.
3. Every page of every InnoDB file is read; a page is written only if its
   LSN is >= `from_lsn` (write_filt.cc:121-129).
4. Output per tablespace: `<name>.delta` (header page with page numbers,
   then the page images) and `<name>.meta` (page size, space id, flags).
5. Non-InnoDB files are copied in full. `backup_type = incremental`.
- With `--page-tracking` the server lists the changed pages and only those
  are read (link to page-tracking.md).

### 4. How an incremental backup is prepared
1. Prepare the full backup with `--apply-redo-only` (no rollback).
2. For each incremental, oldest first:
   `--prepare --apply-redo-only --target-dir=full --incremental-dir=incN`.
   Checks: target is `log-applied`, and its `to_lsn` equals the
   incremental's `from_lsn`, else error (xb:7335-7363).
3. `--parallel` threads write each `.delta` page into the full backup at
   its page number; `.meta` opens or creates the tablespace; tablespaces
   dropped since the base are removed (xb:5841-5990, 7535).
4. The incremental's redo is applied (crash recovery as in section 2).
5. Non-InnoDB and metadata files of the incremental replace those in the
   full backup (bc:1940, bc:2118-2136).
6. The last incremental: omit `--apply-redo-only`, so rollback runs and
   the result is `full-prepared`. `to_lsn`/`last_lsn` advance each step.

### 5. How copy-back works
1. Target `datadir` must be empty (unless `--force-non-empty-directories`).
2. Order: undo tablespaces, create `#innodb_redo`, `ibdata`, binlog +
   index, then the rest with `--parallel` threads, then the buffer pool
   dump, then MyRocks (bc:2408-2575).
3. Compressed/encrypted files are skipped: `--decompress`/`--decrypt` first.
4. Fix ownership (`chown -R mysql:mysql`) and start `mysqld`.

---

## 2. Factual problems (must fix)

1. **"PXB skips backup locks only when every table uses InnoDB"**
   (explanation "When does PXB skip backup locks?", reference "When are
   backup locks skipped?"). Wrong for the default. With `--lock-ddl=ON`
   the backup lock is always taken at start (xb:8109-8112). The "only if
   MyISAM/RocksDB tables exist" check is `lock_tables_maybe()` (bm:984-1003),
   which matters for `--lock-ddl=OFF`. Also the check counts only
   `engine = 'MyISAM' OR 'RocksDB'` (bm:574-579); CSV tables such as
   `mysql.general_log` do NOT count, so the `general_log` example is wrong.

2. **FTWRL on stock MySQL** (needs a decision by the PXB team, maybe a
   test). `lock_tables_maybe()` also runs with ON, before non-InnoDB files
   (bc:1531). On stock MySQL the ON lock sets `instance_locked`, not
   `tables_locked` (bm:907-913), and `have_backup_locks` is false (only
   Percona Server has it, bm:355), so if any MyISAM/RocksDB table exists the
   code goes on to `FLUSH TABLES WITH READ LOCK` (bm:996-1002). The PR says
   FTWRL is a fallback "when backup locks are unavailable" or for
   `--slave-info`. If my reading is right, the docs should say: on MySQL
   (not Percona Server), PXB also takes FTWRL for the non-InnoDB copy when
   MyISAM or RocksDB tables exist. Worth confirming with a quick run.

3. **Backup timeline table / image `xtrabackup-process.png`**: no lock step,
   and data copy and redo end together at "Final sync". In the code the
   InnoDB copy ends first, non-InnoDB files follow, redo keeps copying
   until the `log_status` LSN. Replace with the 5 GIFs.

4. **"A background redo-log thread"**: there are two threads (copier and
   archive monitor), and the first catch-up copy runs in the main thread
   (rl:1046-1073, rl:642). Minor, but the PR calls itself "internals".

5. **Incremental: "copies pages whose LSN is newer than the previous
   backup to_lsn"**: the rule is `>=` (write_filt.cc:121-129). And every
   page is still read unless `--page-tracking` is used; say so, it is the
   main cost of an incremental.

6. **Incremental prepare is one sentence** ("merges `.delta` files ...
   before the final redo and undo passes"). Missing the rule that matters
   most to users: every step except the last needs `--apply-redo-only`,
   and the chain must be applied in order (LSN check, xb:7356-7363).
   Missing that non-InnoDB files come from the latest incremental.

7. **Copy-back order** (explanation + reference): `#innodb_redo` is created
   before `ibdata`, not copied "with the rest in parallel"; the buffer
   pool dump is copied after the parallel part (bc:2408-2575).

8. **`--register-redo-log-consumer`: "The server can pause writes briefly
   when the consumer advances."** The server stalls writes when PXB falls
   behind (redo cannot be reused until the consumer has read it), not when
   it advances. Suggest: "If PXB reads redo slower than the server writes
   it, the server waits for PXB before reusing redo space, which can stall
   writes."

## 3. Smaller points

- `--parallel` for `.delta` apply "available from 8.4.0-3": could not
  confirm the version from code; please check release notes.
- `--use-memory` default 100 MB is right (xb:937). "Raise to 1-2 GB" is
  fine as advice.
- "Final sync" is not a term in the code or logs; readers can't find it.
  Suggest naming the real steps (binlog flush, `log_status`, redo stop).
- Streaming: "Slow networks extend the final-sync phase" — with ON the lock
  is held for the whole backup anyway; a slow stream makes the whole
  backup (and so the lock) longer.
- MyRocks: the paragraph sits in the middle of the backup phase; move to a
  short note in the incremental section.
- Three pages (explanation / how-to / reference) repeat the same lock and
  redo-consumer tables. Once the explanation is split by phase, the
  reference page could keep only the tables.
- Uses `--apply-redo-only`? Not mentioned at all in the PR; it is required
  for incrementals.

## 4. Proposed review comment (to post only if Satya says so)

> Thanks Patrick. I checked the text against the 8.4 code. Two requests:
>
> 1. Structure: split the explanation into one section per phase: full
>    backup, prepare, incremental backup, incremental prepare, copy-back.
>    Each gets an animated diagram (attached). REDUCED lock and page
>    tracking move to their own pages.
> 2. Fixes: the "locks are skipped when all tables are InnoDB" section is
>    only true for `--lock-ddl=OFF`; with the default the lock is always
>    taken at start. Incremental prepare needs the `--apply-redo-only`
>    rule. Copy-back order and the redo consumer wording need small
>    changes. Details with code references in the notes below.
