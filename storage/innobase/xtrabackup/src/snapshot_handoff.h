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

#ifndef XTRABACKUP_SNAPSHOT_HANDOFF_H
#define XTRABACKUP_SNAPSHOT_HANDOFF_H

/** @file
The hand-off of a snapshot backup: the pause in --backup during which an
external party takes a storage snapshot of the data volume and reports its
ID. One state machine drives every transport. */

#include <cstdint>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "snapshot_backup.h"

/** Why a hand-off failed. The code is reported to the peer. */
enum class Snapshot_fail_reason {
  /** No failure. */
  NONE,
  /** The peer asked to abort. */
  ABORTED,
  /** --snapshot-timeout expired. */
  TIMEOUT,
  /** The control channel was closed or the command died. */
  PEER_LOST,
  /** The peer sent something the protocol does not allow. */
  PROTOCOL,
  /** A preflight check refused the backup. */
  PREFLIGHT,
  /** The redo copier failed during the wait. */
  REDO_COPY,
  /** A server operation failed after the snapshot was taken. */
  SERVER,
  /** Local I/O failed. */
  IO
};

/** @return the code of a failure reason as sent to the peer */
const char *snapshot_fail_reason_code(Snapshot_fail_reason reason);

/** States of the hand-off. */
enum class Snapshot_state {
  /** From start until the redo copier runs and the RocksDB checkpoint
  exists. */
  PREPARING,
  /** Announced; waiting for the snapshot. */
  READY,
  /** Snapshot ID accepted; consistency point and stash copy in progress. */
  FINISHING,
  /** Terminal: the backup is complete. */
  DONE,
  /** Terminal: the backup failed. */
  FAILED
};

/** What the snapshot taker reported. */
struct Snapshot_result {
  /** Validated snapshot ID. */
  std::string snapshot_id;
  /** Provider-reported key=value pairs, validated. */
  std::map<std::string, std::string> metadata;
};

/** What xtrabackup tells the snapshot taker when it is ready. */
struct Handoff_info {
  /** UUID of this backup. */
  std::string backup_id;
  /** keep or export. */
  snapshot_mode_t mode{SNAPSHOT_MODE_NONE};
  /** Checkpoint LSN at which the redo copier started. */
  uint64_t from_lsn{0};
  /** Seconds to wait for the snapshot. */
  unsigned timeout{0};
  /** Data directory of the server. */
  std::string datadir;
  /** Returns true if the redo copier has failed. Polled during the wait,
  which must not block the copier. */
  std::function<bool()> redo_failed;
};

/** The final outcome reported to the snapshot taker. */
struct Finish_info {
  /** UUID of this backup. */
  std::string backup_id;
  /** Snapshot ID, if one was accepted. */
  std::string snapshot_id;
  /** Consistency point of the backup. */
  uint64_t lsn_end{0};
  /** Binary log file at the consistency point. */
  std::string binlog_file;
  /** Position in binlog_file. */
  uint64_t binlog_pos{0};
  /** Executed GTID set at the consistency point. */
  std::string gtid_executed;
  /** Why the backup failed; NONE on success. */
  Snapshot_fail_reason reason{Snapshot_fail_reason::NONE};
  /** Text for the failure. */
  std::string message;
};

/** One way of talking to the snapshot taker. */
class Snapshot_transport {
 public:
  virtual ~Snapshot_transport() = default;

  /** @return the transport name written to xtrabackup_snapshot_info */
  virtual const char *name() const = 0;

  /** Announce ready and wait for the snapshot.
  @param[in]  info  what to announce
  @param[out] out   snapshot ID and metadata
  @return false on abort, timeout or a lost peer; see last_reason() */
  virtual bool handoff(const Handoff_info &info, Snapshot_result *out) = 0;

  /** export mode only: obtain the path where the datadir of the snapshot
  can be read.
  @param[in]  snap  the accepted snapshot
  @param[out] path  absolute path
  @return false on failure; see last_reason() */
  virtual bool mount(const Snapshot_result &snap, std::string *path) = 0;

  /** keep mode: wait until the storage provider reports the snapshot
  complete, if the transport has a way to ask. Called after the stash is
  written and before finish(). The hand-off timeout does not apply: a first
  snapshot of a large volume can take hours to complete.
  @param[in]  snap  the accepted snapshot
  @return false if the snapshot did not complete; see last_reason() */
  virtual bool wait_complete(const Snapshot_result &snap [[maybe_unused]]) {
    return true;
  }

  /** Report the final outcome. Best effort.
  @param[in]  ok    true if the backup is complete
  @param[in]  info  outcome details */
  virtual void finish(bool ok, const Finish_info &info) = 0;

  /** @return why the last call failed */
  Snapshot_fail_reason last_reason() const { return m_reason; }

  /** @return text for the last failure */
  const std::string &last_message() const { return m_message; }

 protected:
  /** Record a failure.
  @param[in]  reason   reason code
  @param[in]  message  text
  @return false, for use in a return statement */
  bool fail(Snapshot_fail_reason reason, const std::string &message) {
    m_reason = reason;
    m_message = message;
    return false;
  }

 private:
  /** Reason of the last failure. */
  Snapshot_fail_reason m_reason{Snapshot_fail_reason::NONE};
  /** Text of the last failure. */
  std::string m_message;
};

/** Check a snapshot ID: 1 to 255 bytes of A-Z a-z 0-9 . _ : / -
@param[in]  id  ID as reported
@return true if valid */
[[nodiscard]] bool snapshot_id_is_valid(const std::string &id);

/** Check one metadata pair and add it to a result. A key is [a-z0-9_]{1,64},
a value is up to 255 printable ASCII bytes, and there are at most 32 pairs.
A violation is a failure, never a truncation.
@param[in,out]  result  result to add to
@param[in]      key     key
@param[in]      value   value
@param[out]     error   why the pair was refused
@return true if the pair was added */
[[nodiscard]] bool snapshot_metadata_add(Snapshot_result *result,
                                         const std::string &key,
                                         const std::string &value,
                                         std::string *error);

/** Check that a file descriptor can carry the hand-off: an open, connected
stream socket.
@param[in]  fd     file descriptor given with --snapshot-control-fd
@param[out] error  what is wrong with it
@return true if usable */
[[nodiscard]] bool snapshot_control_fd_check(int fd, std::string *error);

/** Check the path of a mounted snapshot: absolute, up to 4095 printable
ASCII bytes.
@param[in]  path  path as reported
@return true if valid */
[[nodiscard]] bool snapshot_mount_path_is_valid(const std::string &path);

/** The hand-off state machine. It owns the transport, enforces the order of
the steps and keeps what the stash metadata needs. */
class Snapshot_handoff {
 public:
  /** Constructor.
  @param[in]  transport  transport to drive */
  explicit Snapshot_handoff(std::unique_ptr<Snapshot_transport> transport);

  /** @return current state */
  Snapshot_state state() const { return m_state; }

  /** PREPARING to READY to FINISHING: announce ready and wait for the
  snapshot.
  @param[in]  info  what to announce
  @return false if the hand-off failed; the state is then FAILED and the
  failure has been reported to the peer */
  [[nodiscard]] bool handoff(const Handoff_info &info);

  /** FINISHING, export mode: get the readable path of the snapshot.
  @param[out] path  absolute path
  @return false on failure; the state is then FAILED */
  [[nodiscard]] bool mount(std::string *path);

  /** FINISHING to DONE: in keep mode wait for the snapshot to complete,
  then report success.
  @param[in]  info  outcome; backup_id and snapshot_id are filled in here
  @return false if the snapshot did not complete; the state is then FAILED */
  [[nodiscard]] bool done(Finish_info info);

  /** Any non-terminal state to FAILED: report the failure. Does nothing if
  the state is already terminal.
  @param[in]  reason   reason code
  @param[in]  message  text */
  void fail(Snapshot_fail_reason reason, const std::string &message);

  /** @return what the snapshot taker reported; valid from FINISHING on */
  const Snapshot_result &result() const { return m_result; }

  /** @return what was announced */
  const Handoff_info &info() const { return m_info; }

  /** @return name of the transport */
  const char *transport_name() const { return m_transport->name(); }

  /** @return when ready was announced */
  time_t ready_time() const { return m_ready_time; }

  /** @return when the snapshot ID was accepted */
  time_t done_time() const { return m_done_time; }

 private:
  /** The transport. */
  std::unique_ptr<Snapshot_transport> m_transport;
  /** Current state. */
  Snapshot_state m_state{Snapshot_state::PREPARING};
  /** What was announced. */
  Handoff_info m_info;
  /** What the snapshot taker reported. */
  Snapshot_result m_result;
  /** When ready was announced. */
  time_t m_ready_time{0};
  /** When the snapshot ID was accepted. */
  time_t m_done_time{0};
};

/** Create the transport that the options ask for.
@return the transport, or nullptr after printing an error */
std::unique_ptr<Snapshot_transport> snapshot_transport_create();

#endif /* XTRABACKUP_SNAPSHOT_HANDOFF_H */
