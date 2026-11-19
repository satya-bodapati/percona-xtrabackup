# Storyboard (draft 1)

Light background. 1000x600. Colour per actor:
server = indigo, main thread = purple, redo threads = orange, data copy threads = teal,
datasinks = grey, backup target = blue, backup lock = red.

One GIF per phase: xtrabackup-backup.gif, xtrabackup-prepare.gif, xtrabackup-copy-back.gif.

## Scene A: backup (`--lock-ddl=ON`, the default)

Layout: left column MySQL server (SQL, redo log ring with moving write head, InnoDB files,
non-InnoDB files, binary log). Middle: xtrabackup process with one lane per thread:
main thread, redo copier, redo archive monitor, data copy 1..3 (`--parallel=3`), datasinks
(compress / encrypt / xbstream, optional). Right: backup directory, files appear as written.
Bottom: LSN ruler (server LSN, copied redo, start and stop markers).

1. Connect, check version, `LOCK INSTANCE FOR BACKUP`. Lock badge turns red. DML continues.
2. Redo copier starts at the latest checkpoint LSN, writes `xtrabackup_logfile`, loops read/parse/write. Archive monitor lane lights up.
3. Data copy threads copy ibdata1, undo, *.ibd. Redo keeps flowing.
4. Data threads copy non-InnoDB files (MYD, MYI, CSV, sdi). Redo keeps flowing.
5. Main thread: `FLUSH NO_WRITE_TO_BINLOG BINARY LOGS`, `SELECT ... FROM performance_schema.log_status` (LSN, checkpoint, binlog pos, GTID), copies the current binlog, writes xtrabackup_binlog_info.
6. Redo copier reaches log_status LSN and stops. Stop marker on ruler.
7. `UNLOCK INSTANCE`, metadata files written (xtrabackup_checkpoints with to_lsn / last_lsn).

## Scene B: prepare

Pages in a grid, tinted by page LSN (mixed after copy).
8. xtrabackup_logfile becomes the redo log (incremental: .delta merged first; reduced lock: .new/.ren/.del).
9. Roll forward: redo applied; every page reaches last_lsn.
10. Roll back uncommitted transactions (skipped with `--apply-redo-only`).
11. New redo files, backup_type = full-prepared.

## Scene C: copy-back

12. Empty datadir; undo, ibdata, binlog first, rest with `--parallel` threads.

## Where the PR text and the code disagree (for part 2)

- PR: "PXB skips backup locks only when every table uses InnoDB". True only for `--lock-ddl=OFF` (bm:984-1003). With the default ON the lock is always taken at start (xb:8109).
- PR image: no lock step at all, and it shows data copy and redo copy ending together at "final sync". In code the InnoDB copy finishes first, non-InnoDB files follow, and redo keeps copying until log_status.
- PR "redo thread": there are two redo threads (copier + archive monitor), and the first catch-up copy runs in the main thread.
- PR how-to/reference may still say `--apply-log-only`: deprecated alias of `--apply-redo-only` (xb:919-928). To check in part 2.
