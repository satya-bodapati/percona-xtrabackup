# Code facts behind the diagram (PXB 8.4, this worktree)

Paths relative to `storage/innobase/xtrabackup/src/` unless noted.
xb = xtrabackup.cc, bm = backup_mysql.cc, bc = backup_copy.cc, rl = redo_log.cc, dt = ddl_tracker.cc.

## Backup

| # | Fact | Where |
|---|------|-------|
| 1 | `--lock-ddl` default is ON (values ON / OFF / REDUCED) | xb:529, xb:1216, xb:2292-2304 |
| 2 | With ON the backup lock is taken in `xb_init()`, before any copying, and held until the end | xb:8109-8112 |
| 3 | Lock statement: `LOCK TABLES FOR BACKUP` if server has `have_backup_locks` (Percona Server), else `LOCK INSTANCE FOR BACKUP` | bm:893-915 |
| 4 | Startup queries: `SHOW VARIABLES`, version check (major.minor must match) | bm:353, bm:187-232 |
| 5 | Redo start LSN = server's latest checkpoint LSN | rl:57-90 |
| 6 | Redo copied into `xtrabackup_logfile` | rl:1029, xtrabackup.h:34 |
| 7 | ONE redo copier thread; reader/parser/writer are classes it drives (read -> parse -> write per batch) | rl.h:39/117/135, rl:966, rl:1128-1182 |
| 8 | First catch-up copy runs in the main thread, then the copier thread starts | rl:1046-1051, rl:1073 |
| 9 | Copier sleeps `--log-copy-interval` (1000 ms) between batches | xb:285, rl:1197-1229 |
| 10 | Second redo thread: archive monitor, tries `innodb_redo_log_archive_start()`; falls back to reading the redo files | rl:642, rl:725-827, rl:1015 |
| 11 | `--register-redo-log-consumer` default OFF | xb:1883-1888 |
| 12 | `--parallel` (default 1) data copy threads pull ibdata1, undo, .ibd from a shared iterator | xb:1609, xb:4871-4880, xb:3725-3739 |
| 13 | Main thread waits for data threads (polls every 1 s, checks redo errors) | xb:4883-4895 |
| 14 | Datasink chain: compress -> buffer -> encrypt -> xbstream -> local / stdout / fifo | xb:3793-3910 |
| 15 | `--compress-threads`, `--encrypt-threads` are thread pools inside the datasinks | ds_compress.cc:81,148-177; ds_encrypt.cc:126,246 |
| 16 | Non-InnoDB files (MYD MYI MAD MAI MRG ARM ARZ CSM CSV opt sdi) copied by `--parallel` threads after InnoDB copy | bc:325-326, bc:1537, bc:1100 |
| 17 | REDUCED: InnoDB copied without lock, then lock, `FLUSH ENGINE LOGS`, log_status, DDL tracker writes .new/.ren/.del/.crpt and recopies new tables | bc:1494-1522, bc:1580-1591, dt:518-785 |
| 18 | OFF: `lock_tables_maybe` takes lock only if MyISAM/RocksDB tables exist; FTWRL only for `--slave-info` w/o auto_position on non-Percona | bm:984-1003 |
| 19 | `FLUSH NO_WRITE_TO_BINLOG BINARY LOGS` | bc:1600 |
| 20 | `SELECT ... FROM performance_schema.log_status`: binlog file/pos, gtid_executed, InnoDB LSN, LSN_checkpoint | bc:1602, bm:1526-1583 |
| 21 | Copies current binlog up to log_status position + index | bc:1639, bm:1372-1430 |
| 22 | Writes xtrabackup_binlog_info (and slave info) still under lock | bc:1651-1656 |
| 23 | Redo copy stops at log_status.lsn (`stop_at`) | xb:4943, rl:1273-1313 |
| 24 | Unlock after redo stops (`backup_finish` -> `unlock_all`) | bc:1715, bm:1025-1047 |
| 25 | xtrabackup_checkpoints: to_lsn = log_status checkpoint LSN, last_lsn = stop LSN | xb:4968-4971, xb:3032-3051 |
| 26 | Also written: xtrabackup_tablespaces, backup-my.cnf, xtrabackup_info | xb:4999, bc:1758, bc:1767 |
| 27 | Incremental: .delta/.meta per file, pages with FIL_PAGE_LSN >= from LSN; page tracking reads only changed pages | write_filt.cc:89-135, xb:4833-4838 |

Order in the code (default ON): xb_init lock (2) -> redo start (5-10) -> load tablespaces -> data threads (12-13) -> backup_start: non-InnoDB (16), binlog flush (19), log_status (20), binlog copy (21), binlog_info (22) -> redo stop (23) -> metadata (25-26) -> backup_finish unlock (24).
Note: xtrabackup_checkpoints is streamed (xb:4971) BEFORE backup_finish unlocks; the diagram shows unlock and metadata in one last step.

## Prepare

| # | Fact | Where |
|---|------|-------|
| P1 | Accepts full-backuped / log-applied / full-prepared; incremental needs log-applied target with matching LSNs | xb:7335-7363 |
| P2 | `xtrabackup_logfile` renamed to `#innodb_redo/#ib_redo0` | xb:7393, xb:5124-5126 |
| P3 | Reduced-lock files applied: .crpt, .del, .ren, .new | xb:7444-7514 |
| P4 | Incremental: .delta applied in parallel (`--parallel`) | xb:7526, xb:6198-6202 |
| P5 | Redo apply = InnoDB crash recovery, up to last_lsn | xb:7569, xb:2826-2840, srv/srv0start.cc:2118 |
| P6 | `--apply-log-only` is a deprecated alias of `--apply-redo-only` | xb:919-928 |
| P7 | Without it: rollback thread undoes uncommitted trx; XA PREPARED kept unless `--rollback-prepared-trx` | srv0start.cc:2632-2639, trx0trx.cc:855-866 |
| P8 | Full mode recreates redo files; backup_type becomes full-prepared (log-applied with apply-redo-only) | srv0start.cc:2287-2293, xb:7795-7808 |

## Copy-back

| # | Fact | Where |
|---|------|-------|
| C1 | datadir must be empty unless `--force-non-empty-directories` | bc:2295-2296 |
| C2 | Order: undo -> #innodb_redo dir -> ibdata -> binlog -> rest with `--parallel` threads | bc:2408-2533 |
| C3 | Compressed / encrypted files skipped: run `--decompress` / `--decrypt` first | bc:2142-2165 |

## Prepare, in detail (draft 2 of the prepare scene)

Paths relative to `storage/innobase/`.

| # | Fact | Where |
|---|------|-------|
| R1 | Scan loop: read RECV_SCAN_SIZE (4 pages = 64 KB) of redo, parse | log/log0recv.cc:4175-4196, include/log0recv.h:733 |
| R2 | Records go to a hash: space -> page -> list of records | log/log0recv.cc:2734-2800 (recv_add_to_hash_table) |
| R3 | Hash memory limit = buffer pool pages minus frames kept free | log/log0recv.cc:4140-4148 |
| R4 | Hash over limit -> apply batch | log/log0recv.cc:3980-3981 |
| R5 | Batch: for each page, if in buffer pool apply now, else async read of a 32-page area | log/log0recv.cc:1126-1183, 1083-1121 |
| R6 | Read I/O thread applies the records when the read completes | buf/buf0buf.cc:5903-5906 |
| R7 | Apply only if record start_lsn >= page LSN | log/log0recv.cc:3068 |
| R8 | Page LSN := record end LSN, page goes on the flush list | log/log0recv.cc:3127-3129 |
| R9 | End of batch: wait for all pages, flush list via page cleaner, invalidate buffer pool, empty hash | log/log0recv.cc:1336-1370, buf/buf0flu.cc:3155-3165 |
| R10 | Final batch after scan ends | srv/srv0start.cc:2167 |
| R11 | PXB recreates redo files (the copied one is full); used by rollback | srv/srv0start.cc:2287-2293 |
| R12 | trx_sys init reads undo segment headers -> recovered trx list | srv/srv0start.cc:2336, trx/trx0sys.cc:477-559, trx/trx0trx.cc:1096 |
| R13 | Table definitions from SDI in mysql.ibd (needed by rollback) | xtrabackup/src/xtrabackup.cc:2848-2864 |
| R14 | Rollback thread started, prepare waits for it | srv/srv0start.cc:2632-2637, xtrabackup/src/xtrabackup.cc:2867-2870 |
| R15 | Rollback skips PREPARED trx | trx/trx0roll.cc:712-716, trx/trx0trx.cc:855-866 |
| R16 | Shutdown: innodb_end, innodb_fast_shutdown=1 (0 with --export) | xtrabackup/src/xtrabackup.cc:2882-2887, 348, 7626, 7774 |
| R17 | Read I/O threads: --innodb-read-io-threads default 4 | xtrabackup/src/xtrabackup.cc:321, 1713 |
