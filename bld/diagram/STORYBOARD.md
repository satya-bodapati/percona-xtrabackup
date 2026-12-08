# Storyboard

Light background. 1000x600. Colour per actor:
server = indigo, main thread = purple, redo threads = orange, data copy threads = teal,
datasinks = grey, backup target = blue, backup lock = red.

One GIF per phase or feature (see README.md "Decisions"):
xtrabackup-backup.gif, xtrabackup-prepare.gif, xtrabackup-copy-back.gif,
xtrabackup-incremental-backup.gif, xtrabackup-incremental-page-tracking.gif,
xtrabackup-incremental-prepare.gif, xtrabackup-reduced-lock-backup.gif,
xtrabackup-reduced-lock-prepare.gif.

Where they go: "How XtraBackup works" = backup, prepare, incremental-backup,
incremental-prepare, copy-back. Reduced-lock GIFs on the --lock-ddl page,
page-tracking GIF on the page-tracking page.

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

## Scene D: incremental backup, full scan (`--incremental-basedir`)

Left: server with db1/orders.ibd (16 pages) and db1/users.ibd (8 pages) as
squares; orange = page LSN >= from_lsn 1386. Middle: main, redo copier, data
copy 1-3. Right: inc1/ files; bottom right: "pages read → written" counters.
1. from_lsn = full/ to_lsn (or --incremental-lsn), LOCK INSTANCE FOR BACKUP. (I1)
2. Redo copy as in a full backup. (I2)
3. Threads read EVERY page; per page "LSN x >= 1386 → keep / < → skip"; kept
   pages fly to .delta; counters show 16 read → 6 written. (I3)
4. Zoom: .delta = header page ["XTRA", 1 4 5 9 12 14, FFFFFFFF] + page images;
   .meta = page_size, zip_size, space_id, space_flags. (I5, I6)
5. Non-InnoDB in full, log_status, binlog, redo stop, unlock,
   checkpoints backup_type = incremental. (I2, I9)

## Scene E: incremental backup with `--page-tracking`

Same layout; purple dot = page in the server's changed-page list.
1. from_lsn as in D, lock. 2. Redo copy starts (start checkpoint 1655). (xb:8109 lock, then xb:4827)
3. `mysqlbackup_page_track_set(1)`, `get_start_lsn()` (must be <= from_lsn,
   else full scan), `get_changed_pages(1386, 1655)` → #meb/<id>.idx → map. (T2-T5, T11)
4. Threads jump straight to the changed pages; unchanged pages never read;
   mysql.ibd and index-build/encryption tables still full scan. (T7-T9)
5. Same .delta/.meta format. 6. Finish as in D.

## Scene F: incremental prepare chain

Left: cards full/ (target, live backup_type and to_lsn), inc1/, inc2/.
Middle: main, delta apply 1-3, redo apply, rollback thread. Right:
full/db1/orders.ibd as 16 pages with LSN and source label, and
full/xtrabackup_checkpoints.
1. `--prepare --apply-redo-only --target-dir=full`: redo only, no rollback, log-applied. (J7)
2. `--incremental-dir=inc1`: check log-applied and to_lsn = from_lsn. (J1, J2)
3. Delta threads write inc1 pages at page_no x page_size. (J3-J5)
4. inc1 redo applied, still redo only; to_lsn → 1702. (J6, J8)
5. `--incremental-dir=inc2` without --apply-redo-only: deltas, redo, then
   rollback (page 7 → new LSN 2010), full-prepared. (J7)

## Scene G: reduced-lock backup (`--lock-ddl=REDUCED`)

Left: server, lock pill, "other sessions" running DDL, InnoDB files with
space ids. Middle: main, redo copier, data copy 1-3, DDL tracker box.
Right: backup directory.
1. No lock, tracker created. (L1)
2. Files copied without lock; RENAME t1→t2, DROP t_old, CREATE t_new,
   ALTER t_idx ADD INDEX appear in the redo → tracker lines. (L2-L4)
3. LOCK INSTANCE (PS: LOCK TABLES) FOR BACKUP, FLUSH ENGINE LOGS, log_status
   1540; a later DROP waits. (L6)
4. Non-InnoDB files; wait until redo parsed to 1540. (L7)
5. handle_ddl_operations: db1/11.ren, db1/12.del, t_new and t_idx copied
   again as .ibd.new; .crpt mentioned. (L8, L9)
6. Binlog, log_status, redo stop, unlock. (L10)

## Scene H: reduced-lock prepare

Left: backup directory rows, markers labelled, links marker → file.
Middle: order card .crpt, .del, .ren, .new, redo. Right: space id → file map.
1. lock_ddl_type = REDUCED read from xtrabackup_checkpoints. (K1, M1)
2. .crpt deletes enc.ibd. 3. .del deletes space 12. 4. .ren renames
   space 11 to t2. 5. .new files replace the old copies. (M2-M5)
6. Redo + undo; redo file-op records only parsed. (M6)

## Where the PR text and the code disagree (for part 2)

- PR: "PXB skips backup locks only when every table uses InnoDB". True only for `--lock-ddl=OFF` (bm:984-1003). With the default ON the lock is always taken at start (xb:8109).
- PR image: no lock step at all, and it shows data copy and redo copy ending together at "final sync". In code the InnoDB copy finishes first, non-InnoDB files follow, and redo keeps copying until log_status.
- PR "redo thread": there are two redo threads (copier + archive monitor), and the first catch-up copy runs in the main thread.
- PR how-to/reference may still say `--apply-log-only`: deprecated alias of `--apply-redo-only` (xb:919-928). To check in part 2.
