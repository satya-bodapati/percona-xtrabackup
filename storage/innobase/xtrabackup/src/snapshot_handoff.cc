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

#include "snapshot_handoff.h"

#include <cstring>

#include <my_dbug.h>

#include <fil0fil.h>

#include "xb0xb.h"
#include "xtrabackup.h"

/** Longest snapshot ID and metadata value, in bytes. */
static constexpr size_t SNAPSHOT_VALUE_MAX = 255;
/** Longest metadata key, in bytes. */
static constexpr size_t SNAPSHOT_KEY_MAX = 64;
/** Most metadata pairs one snapshot can report. */
static constexpr size_t SNAPSHOT_METADATA_MAX = 32;
/** Longest path of a mounted snapshot, in bytes. */
static constexpr size_t SNAPSHOT_PATH_MAX = 4095;

const char *snapshot_fail_reason_code(Snapshot_fail_reason reason) {
  switch (reason) {
    case Snapshot_fail_reason::NONE:
      return "none";
    case Snapshot_fail_reason::ABORTED:
      return "aborted";
    case Snapshot_fail_reason::TIMEOUT:
      return "timeout";
    case Snapshot_fail_reason::PEER_LOST:
      return "peer_lost";
    case Snapshot_fail_reason::PROTOCOL:
      return "protocol";
    case Snapshot_fail_reason::PREFLIGHT:
      return "preflight";
    case Snapshot_fail_reason::REDO_COPY:
      return "redo_copy";
    case Snapshot_fail_reason::SERVER:
      return "server";
    case Snapshot_fail_reason::IO:
      return "io";
  }
  return "io";
}

/** @return true if every byte of a string is printable ASCII */
static bool is_printable_ascii(const std::string &s) {
  for (unsigned char c : s) {
    if (c < 0x20 || c > 0x7e) {
      return false;
    }
  }
  return true;
}

bool snapshot_id_is_valid(const std::string &id) {
  if (id.empty() || id.size() > SNAPSHOT_VALUE_MAX) {
    return false;
  }
  for (unsigned char c : id) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                    c == ':' || c == '/' || c == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool snapshot_metadata_add(Snapshot_result *result, const std::string &key,
                           const std::string &value, std::string *error) {
  if (key.empty() || key.size() > SNAPSHOT_KEY_MAX) {
    *error = "metadata key must be 1 to 64 bytes";
    return false;
  }
  for (unsigned char c : key) {
    const bool ok =
        (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    if (!ok) {
      *error = "metadata key '" + key + "' has characters outside a-z 0-9 _";
      return false;
    }
  }
  if (value.size() > SNAPSHOT_VALUE_MAX) {
    *error = "value of metadata key '" + key + "' is longer than 255 bytes";
    return false;
  }
  if (!is_printable_ascii(value)) {
    *error = "value of metadata key '" + key + "' is not printable ASCII";
    return false;
  }
  if (result->metadata.count(key) == 0 &&
      result->metadata.size() >= SNAPSHOT_METADATA_MAX) {
    *error = "more than 32 metadata pairs";
    return false;
  }
  result->metadata[key] = value;
  return true;
}

bool snapshot_mount_path_is_valid(const std::string &path) {
  return !path.empty() && path[0] == '/' && path.size() <= SNAPSHOT_PATH_MAX &&
         is_printable_ascii(path);
}

Snapshot_handoff::Snapshot_handoff(
    std::unique_ptr<Snapshot_transport> transport)
    : m_transport(std::move(transport)) {}

bool Snapshot_handoff::handoff(const Handoff_info &info) {
  ut_a(m_state == Snapshot_state::PREPARING);

  m_info = info;
  m_state = Snapshot_state::READY;
  m_ready_time = time(nullptr);

  xb::info() << "Snapshot hand-off: ready, waiting up to " << info.timeout
             << " seconds for the snapshot (transport " << m_transport->name()
             << ")";

  Snapshot_result result;
  if (!m_transport->handoff(info, &result)) {
    fail(m_transport->last_reason(), m_transport->last_message());
    return false;
  }

  /* The transports validate what they parse. Check again here, so that no
  transport can hand an unchecked value to the rest of the backup. */
  if (!snapshot_id_is_valid(result.snapshot_id)) {
    fail(Snapshot_fail_reason::PROTOCOL, "invalid snapshot ID");
    return false;
  }
  Snapshot_result checked;
  checked.snapshot_id = result.snapshot_id;
  for (const auto &pair : result.metadata) {
    std::string error;
    if (!snapshot_metadata_add(&checked, pair.first, pair.second, &error)) {
      fail(Snapshot_fail_reason::PROTOCOL, error);
      return false;
    }
  }

  m_result = std::move(checked);
  m_done_time = time(nullptr);
  m_state = Snapshot_state::FINISHING;

  xb::info() << "Snapshot hand-off: snapshot '" << m_result.snapshot_id
             << "' accepted";
  return true;
}

bool Snapshot_handoff::mount(std::string *path) {
  ut_a(m_state == Snapshot_state::FINISHING);
  ut_a(m_info.mode == SNAPSHOT_MODE_EXPORT);

  std::string reported;
  if (!m_transport->mount(m_result, &reported)) {
    fail(m_transport->last_reason(), m_transport->last_message());
    return false;
  }
  if (!snapshot_mount_path_is_valid(reported)) {
    fail(Snapshot_fail_reason::PROTOCOL,
         "the path of the mounted snapshot is not a valid absolute path");
    return false;
  }

  *path = reported;
  return true;
}

void Snapshot_handoff::done(Finish_info info) {
  ut_a(m_state == Snapshot_state::FINISHING);

  info.backup_id = m_info.backup_id;
  info.snapshot_id = m_result.snapshot_id;
  info.reason = Snapshot_fail_reason::NONE;

  m_state = Snapshot_state::DONE;
  m_transport->finish(true, info);
}

void Snapshot_handoff::fail(Snapshot_fail_reason reason,
                            const std::string &message) {
  if (m_state == Snapshot_state::DONE || m_state == Snapshot_state::FAILED) {
    return;
  }

  xb::error() << "Snapshot backup failed (" << snapshot_fail_reason_code(reason)
              << "): " << message;

  Finish_info info;
  info.backup_id = m_info.backup_id;
  info.snapshot_id = m_result.snapshot_id;
  info.reason = reason;
  info.message = message;

  m_state = Snapshot_state::FAILED;
  m_transport->finish(false, info);
}

#ifdef UNIV_DEBUG
/** Name of the debug sync point that selects and drives the test
transport. */
static const char *const SNAPSHOT_DEBUG_SYNC_POINT = "snapshot_handoff";

/** Test-only transport. xtrabackup suspends itself at the debug sync point
"snapshot_handoff"; the test takes its snapshot and resumes it. Selected by
--debug-sync=snapshot_handoff in debug builds. */
class Snapshot_transport_debug_sync : public Snapshot_transport {
 public:
  const char *name() const override { return "debug-sync"; }

  bool handoff(const Handoff_info &info, Snapshot_result *out) override {
    debug_sync_point(SNAPSHOT_DEBUG_SYNC_POINT);

    if (info.redo_failed && info.redo_failed()) {
      return fail(Snapshot_fail_reason::REDO_COPY, "log copying failed");
    }

    DBUG_EXECUTE_IF("snapshot_handoff_abort", {
      return fail(Snapshot_fail_reason::ABORTED, "abort requested by the test");
    });
    DBUG_EXECUTE_IF("snapshot_handoff_bad_id", {
      out->snapshot_id = "bad id;";
      return true;
    });

    out->snapshot_id = "debug-sync-snapshot";
    out->metadata["provider"] = "debug-sync";
    return true;
  }

  bool mount(const Snapshot_result &, std::string *) override {
    return fail(Snapshot_fail_reason::PROTOCOL,
                "the test transport cannot mount a snapshot");
  }

  void finish(bool ok, const Finish_info &info) override {
    xb::info() << "Snapshot hand-off: test transport finished, "
               << (ok ? "done" : snapshot_fail_reason_code(info.reason));
  }
};
#endif /* UNIV_DEBUG */

std::unique_ptr<Snapshot_transport> snapshot_transport_create() {
#ifdef UNIV_DEBUG
  if (xtrabackup_debug_sync != nullptr &&
      strcmp(xtrabackup_debug_sync, SNAPSHOT_DEBUG_SYNC_POINT) == 0) {
    return std::make_unique<Snapshot_transport_debug_sync>();
  }
#endif /* UNIV_DEBUG */

  xb::error() << "No snapshot transport is available.";
  return nullptr;
}
