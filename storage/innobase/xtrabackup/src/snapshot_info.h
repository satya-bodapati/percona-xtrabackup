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

#ifndef XTRABACKUP_SNAPSHOT_INFO_H
#define XTRABACKUP_SNAPSHOT_INFO_H

/** @file
xtrabackup_snapshot_info: the file that marks a backup directory as the
stash of a snapshot backup and records what the snapshot is. It is written
by --backup and read by --prepare. Command paths, the control fd number and
environment values are never stored in it. */

#include <cstdint>
#include <ctime>
#include <map>
#include <string>

#include "snapshot_backup.h"

/** Name of the file in the stash. */
#define XTRABACKUP_SNAPSHOT_INFO "xtrabackup_snapshot_info"

/** Version of the file format that this code writes and reads. */
constexpr int SNAPSHOT_INFO_VERSION = 1;

/** Contents of xtrabackup_snapshot_info. */
struct Snapshot_info {
  /** Format version. */
  int version{SNAPSHOT_INFO_VERSION};
  /** Kind of snapshot backup. */
  snapshot_mode_t mode{SNAPSHOT_MODE_NONE};
  /** UUID of the backup, the same as in xtrabackup_info. */
  std::string backup_uuid;
  /** ID that the snapshot taker reported. */
  std::string snapshot_id;
  /** Name of the transport used for the hand-off. */
  std::string transport;
  /** Checkpoint LSN at which the redo copier started. */
  uint64_t from_lsn{0};
  /** Consistency point of the backup. */
  uint64_t lsn_end{0};
  /** When xtrabackup announced that it was ready. */
  time_t ready_time{0};
  /** When the snapshot ID was accepted. */
  time_t done_time{0};
  /** Data directory of the server that was backed up. */
  std::string datadir;
  /** Directory of the RocksDB checkpoint that this backup created, relative
  to the datadir; empty if the server has no MyRocks. */
  std::string rocksdb_checkpoint;
  /** Provider-reported pairs, written as meta.<key> = <value>. */
  std::map<std::string, std::string> metadata;

  /** @return the file contents, as "key = value" lines */
  std::string serialize() const;

  /** Parse file contents.
  @param[in]  text   contents of the file
  @param[out] error  what is wrong with them
  @return false if the contents are not a valid version 1 file */
  [[nodiscard]] bool parse(const std::string &text, std::string *error);

  /** Read and parse a file.
  @param[in]  path   file to read
  @param[out] error  why it could not be read or parsed
  @return false on failure */
  [[nodiscard]] bool read(const std::string &path, std::string *error);
};

#endif /* XTRABACKUP_SNAPSHOT_INFO_H */
