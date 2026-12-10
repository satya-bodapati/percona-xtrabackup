/******************************************************
Copyright (c) 2026 Percona LLC and/or its affiliates.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; version 2 of the License.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA

*******************************************************/

#ifndef XTRABACKUP_SNAPSHOT_BACKUP_H
#define XTRABACKUP_SNAPSHOT_BACKUP_H

/** @file
--backup in snapshot mode: the data files are not copied. xtrabackup hands
off to an external party that takes a storage snapshot of the data volume,
then copies redo, binlog and metadata up to the consistency point into a
small backup directory, the stash. */

#include <string>

struct Backup_context;

/** Kind of snapshot backup. It is written to the stash metadata and told
to the snapshot taker. */
enum snapshot_mode_t {
  /** Not a snapshot backup. */
  SNAPSHOT_MODE_NONE = 0,
  /** The data stays in the snapshot; the backup is snapshot plus stash. */
  SNAPSHOT_MODE_KEEP
};

/** --snapshot: take a snapshot backup. */
extern bool opt_snapshot;
/** Kind of snapshot backup; SNAPSHOT_MODE_NONE without --snapshot. Only
keep is available: the data stays in the snapshot. */
extern snapshot_mode_t opt_snapshot_mode;
/** --snapshot-control-fd: inherited socket for the hand-off; -1 when not
given. */
extern int opt_snapshot_control_fd;
/** --snapshot-command: program run at the hand-off. */
extern char *opt_snapshot_command;
/** --snapshot-timeout: seconds to wait in the hand-off. */
extern uint opt_snapshot_timeout;
/** --snapshot-wait-command: returns when the snapshot is complete. */
extern char *opt_snapshot_wait_command;

/** Directory of the doublewrite files of the server, relative to the
datadir; "." for the datadir itself. Set by the preflight checks and
written to backup-my.cnf. */
extern std::string xb_snapshot_doublewrite_dir_rel;

/** innodb_undo_directory of the server, relative to the datadir; "." for
the datadir itself. Set by the preflight checks and written to
backup-my.cnf: the datadir restored from the snapshot keeps the undo
tablespaces where the server had them. */
extern std::string xb_snapshot_undo_dir_rel;

/** Default of --snapshot-timeout, in seconds. */
constexpr uint SNAPSHOT_TIMEOUT_DEFAULT = 300;

/** Parse the name of a snapshot mode, as stored in the stash metadata.
@param[in]  argument  mode name
@param[out] mode      parsed mode
@return false if the value is not a known mode */
[[nodiscard]] bool xb_snapshot_parse_mode(const char *argument,
                                          snapshot_mode_t *mode);

/** @return the name of a snapshot mode as used on the command line */
const char *xb_snapshot_mode_name(snapshot_mode_t mode);

/** Check a command given to --snapshot-command or --snapshot-wait-command: the
path must be absolute and name an existing regular file that the current
user can execute.
@param[in]  option  option name without dashes, for the message
@param[in]  path    option value
@return false, after printing an error, if the command is not usable */
[[nodiscard]] bool xb_snapshot_check_command(const char *option,
                                             const char *path);

/** Refuse snapshot commands that come from a config file which is group or
world writable: whoever can write that file would choose the program that
xtrabackup runs.
@param[in]  argc    original argument count of the process
@param[in]  argv    original arguments of the process
@param[in]  groups  option groups xtrabackup reads client options from
@return false, after printing an error, if such a file sets a command */
[[nodiscard]] bool xb_snapshot_check_command_sources(int argc, char **argv,
                                                     const char **groups);

/** @return true if this --backup is a snapshot backup */
inline bool xb_snapshot_backup() {
  return opt_snapshot_mode != SNAPSHOT_MODE_NONE;
}

/** The hand-off of a snapshot backup, in place of the data file copy:
create the RocksDB checkpoint, announce ready and wait for the snapshot.
The redo copier must be running and the tablespaces loaded. On failure the
abort path has run: the redo copier is stopped, the RocksDB checkpoint is
removed and the server connections are closed, which releases the DDL
lock.
@param[in,out]  context  backup context
@return false if the hand-off failed; the caller must exit */
[[nodiscard]] bool xb_snapshot_backup_handoff(Backup_context &context);

/** Write xtrabackup_snapshot_info, the file that marks the backup as the
stash of a snapshot backup. Call after the consistency point is known and
immediately before xtrabackup_info is written.
@param[in]  context  backup context
@return false if the file could not be written */
[[nodiscard]] bool xb_snapshot_backup_write_info(const Backup_context &context);

/** @return the ID of the snapshot of this backup; empty before the
hand-off has succeeded */
std::string xb_snapshot_backup_id();

/** Report a complete snapshot backup to the snapshot taker. Call after the
last file of the stash has been written. In keep mode this first waits for
the snapshot to be reported complete, if a wait command was given.
@return false if the snapshot did not complete; the caller must exit */
[[nodiscard]] bool xb_snapshot_backup_done();

#endif /* XTRABACKUP_SNAPSHOT_BACKUP_H */
