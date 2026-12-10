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

#include <dirent.h>
#include <fcntl.h>
#include <ftw.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <regex>
#include <string>
#include <vector>

#include <buf0dblwr.h>
#include <fil0fil.h>
#include <log0constants.h>
#include <log0files_io.h>
#include <mach0data.h>
#include <os0file.h>
#include <ut0crc32.h>

#include <my_dbug.h>
#include "backup_copy.h"

#include "snapshot_info.h"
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

bool xb_snapshot_dir_is_inside(const std::string &dir) {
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

  if (!xb_snapshot_dir_is_inside(dir)) {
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

/** Marker in the stash directory: the window check has passed. The redo of
the snapshot, which the check reads, is deleted right after it. */
static const char *const SNAPSHOT_MARK_CHECKED = ".pxb_window_checked";

/** Marker in the stash directory: the files of the snapshot that must not
be used have been deleted. From then on files of the stash are in the
datadir, and deleting by pattern again would delete those. */
static const char *const SNAPSHOT_MARK_DELETED = ".pxb_snapshot_files_deleted";

/** Prefix of the RocksDB checkpoint directories that xtrabackup creates. */
static const char *const SNAPSHOT_ROCKSDB_CHECKPOINT_PREFIX =
    ".xtrabackup_rocksdb_checkpoint_";

/** @return true if a path exists; symbolic links are not followed */
static bool snapshot_exists(const std::string &path) {
  struct stat st;
  return lstat(path.c_str(), &st) == 0;
}

/** @return true if a path is a directory; symbolic links are not followed */
static bool snapshot_is_dir(const std::string &path) {
  struct stat st;
  return lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

/** nftw() callback: remove one entry. */
static int snapshot_remove_entry(const char *path, const struct stat *, int,
                                 struct FTW *) {
  return remove(path);
}

/** Remove a file, or a directory with everything in it. Symbolic links are
removed, never followed. A path that does not exist is not an error.
@param[in]  path  what to remove
@return false, after printing an error, on failure */
static bool snapshot_remove(const std::string &path) {
  struct stat st;
  if (lstat(path.c_str(), &st) != 0) {
    return true;
  }

  int rc;
  if (S_ISDIR(st.st_mode)) {
    rc = nftw(path.c_str(), snapshot_remove_entry, 64, FTW_DEPTH | FTW_PHYS);
  } else {
    rc = unlink(path.c_str());
  }

  if (rc != 0) {
    xb::error() << "Cannot remove '" << path << "': " << strerror(errno);
    return false;
  }
  xb::info() << "Snapshot assembly: removed " << path;
  return true;
}

/** List the entries of a directory, without . and ..
@param[in]  dir      directory
@param[out] entries  names
@return false, after printing an error, if the directory cannot be read */
static bool snapshot_list_dir(const std::string &dir,
                              std::vector<std::string> *entries) {
  DIR *d = opendir(dir.c_str());
  if (d == nullptr) {
    xb::error() << "Cannot read directory '" << dir << "': " << strerror(errno);
    return false;
  }
  while (struct dirent *entry = readdir(d)) {
    if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
      entries->push_back(entry->d_name);
    }
  }
  closedir(d);
  return true;
}

/** Create an empty marker file.
@param[in]  path  marker
@return false, after printing an error, on failure */
static bool snapshot_mark(const std::string &path) {
  const int fd = open(path.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600);
  if (fd < 0) {
    xb::error() << "Cannot create '" << path << "': " << strerror(errno);
    return false;
  }
  fsync(fd);
  close(fd);
  return true;
}

/** Read the checkpoint LSN from the redo log files of a snapshot. It only
needs the two checkpoint headers of each file.
@param[in]  redo_dir  the #innodb_redo directory of the snapshot
@param[out] lsn       the latest checkpoint LSN found
@return false if no valid checkpoint header was found */
static bool snapshot_redo_checkpoint_lsn(const std::string &redo_dir,
                                         lsn_t *lsn) {
  std::vector<std::string> entries;
  if (!snapshot_list_dir(redo_dir, &entries)) {
    return false;
  }

  ut_crc32_init();

  /* Spare files are named #ib_redoN_tmp and hold no checkpoint. */
  static const std::regex redo_name{"#ib_redo[0-9]+"};
  bool found = false;
  *lsn = 0;

  for (const auto &name : entries) {
    if (!std::regex_match(name, redo_name)) {
      continue;
    }

    const std::string path = redo_dir + "/" + name;
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      xb::error() << "Cannot open '" << path << "': " << strerror(errno);
      return false;
    }

    byte header[LOG_FILE_HDR_SIZE];
    const ssize_t len = pread(fd, header, sizeof(header), 0);
    close(fd);
    if (len != static_cast<ssize_t>(sizeof(header))) {
      continue;
    }

    for (const os_offset_t offset : {LOG_CHECKPOINT_1, LOG_CHECKPOINT_2}) {
      const byte *block = header + offset;
      if (log_block_get_checksum(block) !=
          log_block_calc_checksum_crc32(block)) {
        continue;
      }
      const lsn_t checkpoint_lsn = mach_read_from_8(block + LOG_CHECKPOINT_LSN);
      if (checkpoint_lsn > *lsn) {
        *lsn = checkpoint_lsn;
        found = true;
      }
    }
  }

  return found;
}

/** One redo log file of a snapshot. */
struct Snapshot_redo_file {
  /** Path of the file. */
  std::string path;
  /** LSN of the first byte after the file header. */
  lsn_t start_lsn;
  /** LSN after the last byte of the file. */
  lsn_t end_lsn;
};

/** Find the end of the valid redo in the redo log files of a snapshot: scan
block by block from the checkpoint until a block is not full or is not the
block that belongs at that LSN.
@param[in]  redo_dir        the #innodb_redo directory of the snapshot
@param[in]  checkpoint_lsn  where to start, from the checkpoint headers
@param[out] end_lsn         LSN up to which the files hold valid redo
@return false if the scan could not start */
static bool snapshot_redo_end_lsn(const std::string &redo_dir,
                                  lsn_t checkpoint_lsn, lsn_t *end_lsn) {
  std::vector<std::string> entries;
  if (!snapshot_list_dir(redo_dir, &entries)) {
    return false;
  }

  static const std::regex redo_name{"#ib_redo[0-9]+"};
  std::vector<Snapshot_redo_file> files;

  for (const auto &name : entries) {
    if (!std::regex_match(name, redo_name)) {
      continue;
    }
    Snapshot_redo_file file;
    file.path = redo_dir + "/" + name;

    struct stat st;
    byte header[OS_FILE_LOG_BLOCK_SIZE];
    const int fd = open(file.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      return false;
    }
    const bool ok =
        fstat(fd, &st) == 0 && pread(fd, header, sizeof(header), 0) ==
                                   static_cast<ssize_t>(sizeof(header));
    close(fd);
    if (!ok || st.st_size <= static_cast<off_t>(LOG_FILE_HDR_SIZE) ||
        log_block_get_checksum(header) !=
            log_block_calc_checksum_crc32(header)) {
      continue;
    }

    file.start_lsn = mach_read_from_8(header + LOG_HEADER_START_LSN);
    file.end_lsn = file.start_lsn + (st.st_size - LOG_FILE_HDR_SIZE);
    files.push_back(file);
  }

  lsn_t block_lsn =
      ut_uint64_align_down(checkpoint_lsn, OS_FILE_LOG_BLOCK_SIZE);
  bool started = false;

  while (true) {
    const Snapshot_redo_file *file = nullptr;
    for (const auto &f : files) {
      if (f.start_lsn <= block_lsn && block_lsn < f.end_lsn) {
        file = &f;
        break;
      }
    }
    if (file == nullptr) {
      break;
    }

    const int fd = open(file->path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
      break;
    }

    bool more = true;
    while (more && block_lsn < file->end_lsn) {
      byte block[OS_FILE_LOG_BLOCK_SIZE];
      const off_t offset = LOG_FILE_HDR_SIZE + (block_lsn - file->start_lsn);

      if (pread(fd, block, sizeof(block), offset) !=
              static_cast<ssize_t>(sizeof(block)) ||
          log_block_get_hdr_no(block) !=
              log_block_convert_lsn_to_hdr_no(block_lsn)) {
        /* Not written yet, or left over from an earlier use of the file. */
        more = false;
        break;
      }

      /* Of an encrypted block only the header is readable without the key:
      the checksum is in the encrypted part. The block number in the header
      is then the only test; a block left from an earlier use of the file
      has another number. */
      const bool encrypted = log_block_get_encrypt_bit(block);
      const uint32_t data_len =
          log_block_get_data_len(block) & ~LOG_BLOCK_ENCRYPT_BIT_MASK;

      if (data_len < LOG_BLOCK_HDR_SIZE || data_len > OS_FILE_LOG_BLOCK_SIZE ||
          (!encrypted && log_block_get_checksum(block) !=
                             log_block_calc_checksum_crc32(block))) {
        more = false;
        break;
      }

      started = true;
      if (data_len < OS_FILE_LOG_BLOCK_SIZE) {
        /* The last, partly filled block. */
        block_lsn += data_len;
        more = false;
        break;
      }
      block_lsn += OS_FILE_LOG_BLOCK_SIZE;
    }
    close(fd);

    if (!more) {
      break;
    }
  }

  *end_lsn = block_lsn;
  return started;
}

/** The window check: the stash and the snapshot must belong together. The
copied redo starts at from_lsn; if the snapshot's own checkpoint is before
it, the pages of the snapshot are older than the first copied redo record
and there is a gap that cannot be filled. And the redo of the snapshot must
not reach past lsn_end, the consistency point: then the snapshot was taken
after it, and its pages can hold changes that the backup must not have.
@param[in]  target  datadir restored from the snapshot
@param[in]  info    stash metadata
@return false, after printing an error, if the check fails */
static bool snapshot_window_check(const std::string &target,
                                  const Snapshot_info &info) {
  const std::string redo_dir = target + "/#innodb_redo";

  if (!snapshot_is_dir(redo_dir)) {
    xb::error() << "'" << redo_dir
                << "' does not exist. It is needed to check that the "
                   "snapshot and the stash belong together. Is '"
                << target << "' a data directory restored from snapshot '"
                << info.snapshot_id << "'?";
    return false;
  }

  lsn_t checkpoint_lsn;
  if (!snapshot_redo_checkpoint_lsn(redo_dir, &checkpoint_lsn)) {
    xb::error() << "No valid checkpoint found in '" << redo_dir
                << "'. Cannot check that the snapshot and the stash belong "
                   "together.";
    return false;
  }

  lsn_t redo_end_lsn = 0;
  const bool have_end =
      snapshot_redo_end_lsn(redo_dir, checkpoint_lsn, &redo_end_lsn);

  xb::info() << "Snapshot window check: redo copy starts at LSN "
             << info.from_lsn << ", the snapshot's checkpoint is at LSN "
             << checkpoint_lsn << ", the snapshot's redo ends at LSN "
             << (have_end ? std::to_string(redo_end_lsn) : "(unknown)")
             << ", consistency point is LSN " << info.lsn_end;

  if (info.from_lsn > checkpoint_lsn) {
    xb::error() << "The snapshot is older than the stash: its checkpoint LSN "
                << checkpoint_lsn << " is before the LSN " << info.from_lsn
                << " at which the redo copy of backup " << info.backup_uuid
                << " starts. The redo between them is missing. This data "
                   "directory was not restored from snapshot '"
                << info.snapshot_id << "'.";
    return false;
  }

  if (!have_end) {
    xb::warn() << "Could not find the end of the redo in '" << redo_dir
               << "'. Cannot check that the snapshot was taken before the "
                  "consistency point of the backup.";
  } else if (redo_end_lsn > info.lsn_end) {
    xb::error() << "The snapshot is newer than the stash: its redo reaches "
                   "LSN "
                << redo_end_lsn << ", past the consistency point LSN "
                << info.lsn_end << " of backup " << info.backup_uuid
                << ". The snapshot was taken after xtrabackup was told it "
                   "was done, or this data directory was not restored from "
                   "snapshot '"
                << info.snapshot_id << "'.";
    return false;
  }

  return true;
}

/** @return true if a file starts with the magic bytes of a binary log or
relay log */
static bool snapshot_is_binlog(const std::string &path) {
  static const unsigned char magic[4] = {0xfe, 'b', 'i', 'n'};
  unsigned char buf[4];

  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    return false;
  }
  const ssize_t len = read(fd, buf, sizeof(buf));
  close(fd);
  return len == 4 && memcmp(buf, magic, 4) == 0;
}

/** Assembly step 1: delete from the restored datadir what must not be used
from the snapshot. Its redo ends at the snapshot instant while the stash
brings the redo up to the consistency point; its binary logs can be torn
and are replaced by the one in the stash; the live RocksDB directory is
replaced by the checkpoint.
@param[in]  target  datadir restored from the snapshot
@param[in]  info    stash metadata
@return false on failure */
static bool snapshot_delete_snapshot_files(const std::string &target,
                                           const Snapshot_info &info) {
  std::vector<std::string> entries;
  if (!snapshot_list_dir(target, &entries)) {
    return false;
  }

  static const std::regex ibtmp{"ibtmp[0-9]+"};

  for (const auto &name : entries) {
    const std::string path = target + "/" + name;
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) {
      continue;
    }

    bool remove_it = false;

    if (S_ISDIR(st.st_mode)) {
      remove_it =
          name == "#innodb_redo" || name == "#innodb_temp" ||
          name == ".rocksdb" ||
          /* Checkpoints of other backups, or left by a killed server. */
          (name.compare(0, strlen(SNAPSHOT_ROCKSDB_CHECKPOINT_PREFIX),
                        SNAPSHOT_ROCKSDB_CHECKPOINT_PREFIX) == 0 &&
           name != info.rocksdb_checkpoint);
    } else if (S_ISSOCK(st.st_mode)) {
      remove_it = true;
    } else if (S_ISREG(st.st_mode)) {
      const auto ends_with = [&name](const char *suffix) {
        const size_t len = strlen(suffix);
        return name.size() >= len &&
               name.compare(name.size() - len, len, suffix) == 0;
      };
      remove_it =
          std::regex_match(name, ibtmp) || name == "auto.cnf" ||
          ends_with(".pid") || ends_with(".sock.lock") ||
          /* Binary log and relay log index files */
          ends_with(".index") ||
          /* A restored node must not start with the identity, the cluster
          view or the write-set cache of the node the snapshot came from. */
          name == "grastate.dat" || name == "gvwstate.dat" ||
          name == "galera.cache" ||
          /* Binary logs and relay logs, whatever they are named */
          snapshot_is_binlog(path);
    }

    if (remove_it && !snapshot_remove(path)) {
      return false;
    }
  }
  return true;
}

/** Assembly step 3: move every file of the stash into the datadir at the
same relative path, replacing what is there.
@param[in]  stash   directory to move from
@param[in]  target  directory to move to
@return false on failure */
static bool snapshot_move_stash(const std::string &stash,
                                const std::string &target) {
  std::vector<std::string> entries;
  if (!snapshot_list_dir(stash, &entries)) {
    return false;
  }

  for (const auto &name : entries) {
    if (name == SNAPSHOT_MARK_CHECKED || name == SNAPSHOT_MARK_DELETED) {
      continue;
    }

    const std::string src = stash + "/" + name;
    const std::string dst = target + "/" + name;

    if (snapshot_is_dir(src)) {
      if (!snapshot_is_dir(dst)) {
        /* Not a directory in the datadir: replace whatever is there. */
        if (!snapshot_remove(dst)) {
          return false;
        }
        if (mkdir(dst.c_str(), 0750) != 0) {
          xb::error() << "Cannot create '" << dst << "': " << strerror(errno);
          return false;
        }
      }
      if (!snapshot_move_stash(src, dst)) {
        return false;
      }
      continue;
    }

    /* The stash is on the same filesystem by construction: it is inside
    the datadir. */
    if (rename(src.c_str(), dst.c_str()) != 0) {
      xb::error() << "Cannot move '" << src << "' to '" << dst
                  << "': " << strerror(errno);
      return false;
    }

    DBUG_EXECUTE_IF("snapshot_assembly_stop_while_moving", {
      xb::error() << "DEBUG: stopping after moving " << src;
      exit(EXIT_FAILURE);
    });
  }
  return true;
}

/** Assemble a datadir restored from a snapshot with its stash.
@param[in]  target  datadir restored from the snapshot
@param[in]  stash   the .pxb_stash directory inside it
@param[in]  info    stash metadata
@return false on failure */
static bool snapshot_assemble(const std::string &target,
                              const std::string &stash,
                              const Snapshot_info &info) {
  const std::string mark_checked = stash + "/" + SNAPSHOT_MARK_CHECKED;
  const std::string mark_deleted = stash + "/" + SNAPSHOT_MARK_DELETED;

  if (!snapshot_exists(mark_checked)) {
    if (!snapshot_window_check(target, info) || !snapshot_mark(mark_checked)) {
      return false;
    }
  }

  /* Step 1 */
  if (!snapshot_exists(mark_deleted)) {
    xb::info() << "Snapshot assembly: removing the files of the snapshot "
                  "that are replaced by the stash";
    if (!snapshot_delete_snapshot_files(target, info) ||
        !snapshot_mark(mark_deleted)) {
      return false;
    }
  }

  DBUG_EXECUTE_IF("snapshot_assembly_stop_after_delete", {
    xb::error() << "DEBUG: stopping after deleting the snapshot's files";
    exit(EXIT_FAILURE);
  });

  /* Step 2: the RocksDB checkpoint this backup created becomes the RocksDB
  directory. If it is gone and .rocksdb exists, an earlier run did it. */
  if (!info.rocksdb_checkpoint.empty()) {
    const std::string checkpoint = target + "/" + info.rocksdb_checkpoint;
    const std::string rocksdb = target + "/.rocksdb";

    if (snapshot_is_dir(checkpoint)) {
      if (rename(checkpoint.c_str(), rocksdb.c_str()) != 0) {
        xb::error() << "Cannot rename '" << checkpoint << "' to '" << rocksdb
                    << "': " << strerror(errno);
        return false;
      }
      xb::info() << "Snapshot assembly: renamed " << checkpoint << " to "
                 << rocksdb;
    } else if (!snapshot_is_dir(rocksdb)) {
      xb::error() << "The RocksDB checkpoint '" << checkpoint
                  << "' of this backup is not in the data directory. Was it "
                     "restored from snapshot '"
                  << info.snapshot_id << "'?";
      return false;
    }
  }

  /* Step 3 */
  xb::info() << "Snapshot assembly: moving the stash into the data directory";
  if (!snapshot_move_stash(stash, target)) {
    return false;
  }

  /* Step 4, last: without the stash directory the target is an assembled
  snapshot backup. */
  return snapshot_remove(stash);
}

/** Look for a file in the stash that xtrabackup wrote compressed or
encrypted. Such a stash must be decrypted and decompressed before it is
moved into the data directory: --prepare cannot read these files, and
would find that out only after the files of the snapshot were deleted.
@param[in]  dir    directory to search, with its subdirectories
@param[out] found  path of the first such file
@return true if there is one */
static bool snapshot_find_packed(const std::string &dir, std::string *found) {
  std::vector<std::string> entries;
  if (!snapshot_list_dir(dir, &entries)) {
    return false;
  }

  static const std::regex packed{".*\\.(xbcrypt|zst|lz4|qp)"};

  for (const auto &name : entries) {
    const std::string path = dir + "/" + name;
    if (snapshot_is_dir(path)) {
      if (snapshot_find_packed(path, found)) {
        return true;
      }
    } else if (std::regex_match(name, packed)) {
      *found = path;
      return true;
    }
  }
  return false;
}

bool xb_snapshot_prepare(const char *target_dir) {
  const std::string target = target_dir;
  const std::string stash = target + "/" + SNAPSHOT_STASH_DIR;
  const std::string stash_info = stash + "/" + XTRABACKUP_SNAPSHOT_INFO;
  const std::string target_info = target + "/" + XTRABACKUP_SNAPSHOT_INFO;

  Snapshot_info info;
  std::string error;

  if (snapshot_is_dir(stash)) {
    /* A datadir restored from a snapshot, with the stash beside it. If an
    earlier run was interrupted while moving the stash, the metadata may
    already be in the datadir. */
    /* Before anything else: the metadata can be encrypted too. */
    std::string packed;
    if (snapshot_find_packed(stash, &packed)) {
      xb::error() << "The stash holds the compressed or encrypted file '"
                  << packed
                  << "'. Run xtrabackup --decrypt and --decompress with "
                     "--remove-original and --target-dir="
                  << stash << " first.";
      return false;
    }

    const bool info_moved = !snapshot_exists(stash_info);
    if (info_moved && !snapshot_exists(target_info)) {
      xb::error() << "'" << stash << "' has no " << XTRABACKUP_SNAPSHOT_INFO
                  << ". It is not the stash of a snapshot backup.";
      return false;
    }
    if (!info.read(info_moved ? target_info : stash_info, &error)) {
      xb::error() << error;
      return false;
    }

    /* xtrabackup_info is the last file --backup writes. */
    if (!snapshot_exists(stash + "/" + XTRABACKUP_INFO) &&
        !snapshot_exists(target + "/" + XTRABACKUP_INFO)) {
      xb::error() << "The stash in '" << stash << "' has no " << XTRABACKUP_INFO
                  << ": the backup did not complete and cannot be used.";
      return false;
    }

    xb::info() << "Snapshot backup " << info.backup_uuid << " of snapshot '"
               << info.snapshot_id << "': assembling the data directory";

    if (!snapshot_assemble(target, stash, info)) {
      return false;
    }

    xb_snapshot_recover_torn_pages = true;
    return true;
  }

  if (!snapshot_exists(target_info)) {
    /* An ordinary backup. */
    return true;
  }

  if (!info.read(target_info, &error)) {
    xb::error() << error;
    return false;
  }

  if (!snapshot_exists(target + "/ibdata1") &&
      !snapshot_exists(target + "/mysql.ibd")) {
    xb::error() << "'" << target
                << "' holds only the files that xtrabackup wrote for a "
                   "snapshot backup; the data is in snapshot '"
                << info.snapshot_id
                << "'. Restore the volume from that snapshot first, place "
                   "these files in the directory "
                << SNAPSHOT_STASH_DIR
                << " inside the restored data directory, and run --prepare "
                   "with --target-dir set to that data directory.";
    return false;
  }

  /* Assembled by an earlier run. */
  xb_snapshot_recover_torn_pages = true;
  return true;
}
