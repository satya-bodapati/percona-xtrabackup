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

#include "snapshot_prepare.h"

#include <cstring>
#include <regex>
#include <string>
#include <vector>

#include <buf0dblwr.h>
#include <fil0fil.h>
#include <os0file.h>

#include "xb0xb.h"

bool xb_snapshot_recover_torn_pages = false;

char *xb_snapshot_doublewrite_dir = nullptr;

/** Name of the doublewrite directory of a snapshot backup, relative to the
target directory, which is the current directory during --prepare.
@return "." for the target directory itself, or the configured path */
static std::string snapshot_dblwr_dir() {
  if (xb_snapshot_doublewrite_dir == nullptr ||
      *xb_snapshot_doublewrite_dir == '\0') {
    return ".";
  }
  return xb_snapshot_doublewrite_dir;
}

/** Check that a doublewrite directory stays inside the target directory.
The value comes from backup-my.cnf; a snapshot holds only the data volume,
so a path that leaves it cannot be right.
@param[in]  dir  directory as configured
@return true if the path is relative and has no ".." component */
static bool snapshot_dblwr_dir_is_inside(const std::string &dir) {
  if (Fil_path::is_absolute_path(dir)) {
    return false;
  }

  size_t start = 0;
  while (start <= dir.size()) {
    size_t end = dir.find(OS_PATH_SEPARATOR, start);
    if (end == std::string::npos) {
      end = dir.size();
    }
    if (dir.compare(start, end - start, "..") == 0) {
      return false;
    }
    start = end + 1;
  }
  return true;
}

bool xb_snapshot_dblwr_recovery_init() {
  ut_ad(xb_snapshot_recover_torn_pages);

  const std::string dir = snapshot_dblwr_dir();

  if (!snapshot_dblwr_dir_is_inside(dir)) {
    xb::error() << "innodb_doublewrite_dir '" << dir
                << "' must be a path inside the target directory.";
    return false;
  }

  bool exists;
  os_file_type_t type;
  os_file_status(dir.c_str(), &exists, &type);

  if (!exists || type != OS_FILE_TYPE_DIR) {
    xb::error() << "Doublewrite directory '" << dir
                << "' of the snapshot backup does not exist. Torn pages "
                   "cannot be repaired without the doublewrite files.";
    return false;
  }

  dblwr::dir.assign(dir);
  dblwr::recv::xb_recover_torn_pages = true;

  xb::info() << "Snapshot backup: torn pages are repaired from the "
                "doublewrite files in '"
             << dir << "'";
  return true;
}

bool xb_snapshot_dblwr_remove_files() {
  const std::string dir = snapshot_dblwr_dir();
  /* The server names them #ib_<page size>_<id>.dblwr */
  static const std::regex dblwr_name{"#ib_[0-9]+_[0-9]+\\.dblwr"};
  std::vector<std::string> files;

  if (!os_file_scan_directory(
          dir.c_str(),
          [&](const char *path, const char *file_name) {
            if (std::regex_match(file_name, dblwr_name)) {
              files.push_back(std::string{path} + OS_PATH_SEPARATOR +
                              file_name);
            }
          },
          false)) {
    xb::error() << "Cannot scan the doublewrite directory '" << dir << "'";
    return false;
  }

  bool ok = true;
  for (const auto &file : files) {
    if (unlink(file.c_str()) != 0 && errno != ENOENT) {
      xb::error() << "Cannot remove doublewrite file '" << file
                  << "': " << strerror(errno);
      ok = false;
    } else {
      xb::info() << "Removed doublewrite file " << file;
    }
  }
  return ok;
}
