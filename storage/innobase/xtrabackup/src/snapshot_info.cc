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

#include "snapshot_info.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

/** Format a time as UTC, for example 2026-12-10T12:00:01Z.
@param[in]  t  time
@return the text */
static std::string snapshot_format_time(time_t t) {
  struct tm tm;
  char buf[32];
  gmtime_r(&t, &tm);
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

/** Parse a time written by snapshot_format_time().
@param[in]  text  text
@param[out] t     time
@return false if the text is not in that format */
static bool snapshot_parse_time(const std::string &text, time_t *t) {
  struct tm tm;
  memset(&tm, 0, sizeof(tm));
  const char *end = strptime(text.c_str(), "%Y-%m-%dT%H:%M:%SZ", &tm);
  if (end == nullptr || *end != '\0') {
    return false;
  }
  *t = timegm(&tm);
  return true;
}

/** Parse an unsigned decimal number.
@param[in]  text   text
@param[out] value  number
@return false if the text is not a number */
static bool snapshot_parse_uint(const std::string &text, uint64_t *value) {
  if (text.empty() ||
      text.find_first_not_of("0123456789") != std::string::npos) {
    return false;
  }
  errno = 0;
  *value = strtoull(text.c_str(), nullptr, 10);
  return errno == 0;
}

std::string Snapshot_info::serialize() const {
  std::ostringstream s;

  s << "version = " << version << "\n"
    << "mode = " << xb_snapshot_mode_name(mode) << "\n"
    << "backup_uuid = " << backup_uuid << "\n"
    << "snapshot_id = " << snapshot_id << "\n"
    << "transport = " << transport << "\n"
    << "from_lsn = " << from_lsn << "\n"
    << "lsn_end = " << lsn_end << "\n"
    << "ready_time = " << snapshot_format_time(ready_time) << "\n"
    << "done_time = " << snapshot_format_time(done_time) << "\n"
    << "datadir = " << datadir << "\n";

  if (!rocksdb_checkpoint.empty()) {
    s << "rocksdb_checkpoint = " << rocksdb_checkpoint << "\n";
  }

  for (const auto &pair : metadata) {
    s << "meta." << pair.first << " = " << pair.second << "\n";
  }

  return s.str();
}

bool Snapshot_info::parse(const std::string &text, std::string *error) {
  *this = Snapshot_info();
  version = 0;

  std::istringstream in(text);
  std::string line;
  bool have_mode = false;
  bool have_from_lsn = false;
  bool have_lsn_end = false;

  while (std::getline(in, line)) {
    if (line.empty()) {
      continue;
    }

    const size_t sep = line.find(" = ");
    if (sep == std::string::npos || sep == 0) {
      /* A value may be empty, written as "key = " */
      if (line.size() > 2 && line.compare(line.size() - 2, 2, " =") == 0) {
        line += " ";
      } else {
        *error = "malformed line '" + line + "'";
        return false;
      }
    }

    const size_t pos = line.find(" = ");
    const std::string key = line.substr(0, pos);
    const std::string value = line.substr(pos + 3);
    uint64_t number = 0;

    if (key == "version") {
      if (!snapshot_parse_uint(value, &number)) {
        *error = "invalid version '" + value + "'";
        return false;
      }
      version = static_cast<int>(number);
    } else if (key == "mode") {
      if (!xb_snapshot_parse_mode(value.c_str(), &mode)) {
        *error = "unknown mode '" + value + "'";
        return false;
      }
      have_mode = true;
    } else if (key == "backup_uuid") {
      backup_uuid = value;
    } else if (key == "snapshot_id") {
      snapshot_id = value;
    } else if (key == "transport") {
      transport = value;
    } else if (key == "from_lsn") {
      if (!snapshot_parse_uint(value, &from_lsn)) {
        *error = "invalid from_lsn '" + value + "'";
        return false;
      }
      have_from_lsn = true;
    } else if (key == "lsn_end") {
      if (!snapshot_parse_uint(value, &lsn_end)) {
        *error = "invalid lsn_end '" + value + "'";
        return false;
      }
      have_lsn_end = true;
    } else if (key == "ready_time") {
      if (!snapshot_parse_time(value, &ready_time)) {
        *error = "invalid ready_time '" + value + "'";
        return false;
      }
    } else if (key == "done_time") {
      if (!snapshot_parse_time(value, &done_time)) {
        *error = "invalid done_time '" + value + "'";
        return false;
      }
    } else if (key == "datadir") {
      datadir = value;
    } else if (key == "rocksdb_checkpoint") {
      rocksdb_checkpoint = value;
    } else if (key.compare(0, 5, "meta.") == 0 && key.size() > 5) {
      metadata[key.substr(5)] = value;
    }
    /* Other keys belong to a later writer of the same version: ignore. */
  }

  if (version != SNAPSHOT_INFO_VERSION) {
    *error = "unsupported version " + std::to_string(version);
    return false;
  }
  if (!have_mode) {
    *error = "no mode";
    return false;
  }
  if (snapshot_id.empty()) {
    *error = "no snapshot_id";
    return false;
  }
  if (!have_from_lsn || !have_lsn_end) {
    *error = "no from_lsn or lsn_end";
    return false;
  }
  if (from_lsn > lsn_end) {
    *error = "from_lsn is after lsn_end";
    return false;
  }
  return true;
}

bool Snapshot_info::read(const std::string &path, std::string *error) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    *error = "cannot open '" + path + "': " + strerror(errno);
    return false;
  }

  std::ostringstream text;
  text << file.rdbuf();

  if (!parse(text.str(), error)) {
    *error = "'" + path + "': " + *error;
    return false;
  }
  return true;
}
