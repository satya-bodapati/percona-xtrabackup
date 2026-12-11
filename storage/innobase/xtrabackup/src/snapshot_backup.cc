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

#include "snapshot_backup.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>

#include <my_alloc.h>
#include <my_default.h>
#include <my_sys.h>

#include <fil0fil.h>
#include <sql/mysqld.h>

#include "backup_conn.h"
#include "backup_copy.h"
#include "backup_mysql.h"
#include "redo_log.h"
#include "snapshot_handoff.h"
#include "snapshot_info.h"
#include "xb0xb.h"
#include "xtrabackup.h"

bool opt_snapshot = false;
snapshot_mode_t opt_snapshot_mode = SNAPSHOT_MODE_NONE;
int opt_snapshot_control_fd = -1;
char *opt_snapshot_command = nullptr;
uint opt_snapshot_timeout = SNAPSHOT_TIMEOUT_DEFAULT;

bool xb_snapshot_parse_mode(const char *argument, snapshot_mode_t *mode) {
  if (argument == nullptr) {
    return false;
  }
  if (strcasecmp(argument, "keep") == 0) {
    *mode = SNAPSHOT_MODE_KEEP;
    return true;
  }
  return false;
}

const char *xb_snapshot_mode_name(snapshot_mode_t mode) {
  switch (mode) {
    case SNAPSHOT_MODE_KEEP:
      return "keep";
    case SNAPSHOT_MODE_NONE:
      break;
  }
  return "none";
}

bool xb_snapshot_check_command(const char *option, const char *path) {
  if (path == nullptr || *path != '/') {
    xb::error() << "--" << option << " must be an absolute path, got '"
                << (path ? path : "") << "'.";
    return false;
  }

  struct stat st;
  if (stat(path, &st) != 0) {
    xb::error() << "--" << option << ": cannot find '" << path
                << "': " << strerror(errno);
    return false;
  }

  if (!S_ISREG(st.st_mode)) {
    xb::error() << "--" << option << ": '" << path
                << "' is not a regular file.";
    return false;
  }

  if (access(path, X_OK) != 0) {
    xb::error() << "--" << option << ": '" << path
                << "' is not executable by the current user.";
    return false;
  }

  return true;
}

/** The command options, as they are spelled in a config file or on the
command line once dashes and underscores are made equal. */
static const char *const snapshot_command_options[] = {"snapshot-command"};

/** Match an argument of the form --name[=value] against a command option.
Underscores and dashes in the name are equivalent, as for every option.
@param[in]  arg  argument, with the leading dashes
@return the command option it sets, or nullptr */
static const char *snapshot_command_option_of(const char *arg) {
  if (arg == nullptr || strncmp(arg, "--", 2) != 0) {
    return nullptr;
  }
  arg += 2;

  const char *end = strchr(arg, '=');
  std::string name = end ? std::string(arg, end - arg) : std::string(arg);
  for (auto &c : name) {
    if (c == '_') c = '-';
  }

  for (const char *option : snapshot_command_options) {
    if (name == option) {
      return option;
    }
  }
  return nullptr;
}

/** State of the scan of the config files. */
struct Snapshot_cnf_scan {
  /** Option groups that xtrabackup reads. */
  const char **groups;
  /** Command options that the command line sets; they override the files. */
  std::set<std::string> on_command_line;
  /** Config file and the command option it sets, in the order read. */
  std::vector<std::pair<std::string, std::string>> found;
};

/** Callback of my_search_option_files(): note the config files that set a
snapshot command option.
@param[in,out]  in_ctx      Snapshot_cnf_scan
@param[in]      group_name  group the option is in
@param[in]      option      option as --name=value, or nullptr for a group
@param[in]      cnf_file    config file being read
@return 0 */
static int snapshot_cnf_option(void *in_ctx, const char *group_name,
                               const char *option, const char *cnf_file) {
  auto *scan = static_cast<Snapshot_cnf_scan *>(in_ctx);

  if (option == nullptr || cnf_file == nullptr) {
    return 0;
  }

  bool known_group = false;
  for (const char **group = scan->groups; *group != nullptr; group++) {
    if (strcmp(*group, group_name) == 0) {
      known_group = true;
      break;
    }
  }
  if (!known_group) {
    return 0;
  }

  const char *command_option = snapshot_command_option_of(option);
  if (command_option != nullptr &&
      scan->on_command_line.count(command_option) == 0) {
    scan->found.emplace_back(cnf_file, command_option);
  }
  return 0;
}

bool xb_snapshot_check_command_sources(int argc, char **argv,
                                       const char **groups) {
  Snapshot_cnf_scan scan;
  scan.groups = groups;

  for (int i = 1; i < argc; i++) {
    const char *option = snapshot_command_option_of(argv[i]);
    if (option != nullptr) {
      scan.on_command_line.insert(option);
    }
  }

  /* Find the directories that are searched for config files. The argument
  vector is modified by the call, so work on a copy. */
  MEM_ROOT alloc{PSI_NOT_INSTRUMENTED, 512};
  std::vector<char *> args(argv, argv + argc);
  args.push_back(nullptr);
  int my_argc = argc;
  char **my_argv = args.data();
  const char **dirs = nullptr;

  if (my_load_defaults("my", groups, &my_argc, &my_argv, &alloc, &dirs)) {
    xb::error() << "Cannot read the config files to check where the "
                   "snapshot commands come from.";
    return false;
  }

  std::vector<char *> scan_args(argv, argv + argc);
  scan_args.push_back(nullptr);
  int scan_argc = argc;
  char **scan_argv = scan_args.data();
  uint args_used = 0;

  if (my_search_option_files("my", &scan_argc, &scan_argv, &args_used,
                             snapshot_cnf_option, &scan, dirs, false,
                             false) != 0) {
    xb::error() << "Cannot read the config files to check where the "
                   "snapshot commands come from.";
    return false;
  }

  for (const auto &entry : scan.found) {
    struct stat st;
    if (stat(entry.first.c_str(), &st) != 0) {
      continue;
    }
    if (st.st_mode & (S_IWGRP | S_IWOTH)) {
      xb::error() << "--" << entry.second << " is set in config file '"
                  << entry.first
                  << "', which is group or world writable. Anyone who can "
                     "write that file chooses the program xtrabackup runs. "
                     "Remove the write permission or give the command on "
                     "the command line.";
      return false;
    }
  }

  return true;
}

/** The hand-off of this backup. Lives until the process exits, because the
exit handler reports a late failure through it. */
static Snapshot_handoff *snapshot_handoff = nullptr;

/** Exit handler: xtrabackup leaves through exit() on most errors. If that
happens after the hand-off started and before the backup is complete, tell
the snapshot taker that the backup failed. The server releases the DDL lock
and the RocksDB checkpoint when the connection drops. */
static void snapshot_backup_at_exit() {
  if (snapshot_handoff != nullptr) {
    snapshot_handoff->fail(Snapshot_fail_reason::SERVER,
                           "the backup failed after the hand-off started");
  }
}

std::string xb_snapshot_doublewrite_dir_rel = ".";
std::string xb_snapshot_undo_dir_rel = ".";

/** Read one value from the server.
@param[in]  query  query returning one row with one non-NULL column
@return the value, empty if there is no row */
static std::string snapshot_server_value(const char *query) {
  char *value = read_mysql_one_value(main_conn(), query);
  std::string result = value != nullptr ? value : "";
  free(value);
  return result;
}

/** Resolve a path of the server and check that it is inside the datadir.
A snapshot holds one volume, so everything InnoDB and MyRocks need must be
under the datadir.
@param[in]  path          path as the server has it; relative paths are
                          relative to the datadir
@param[in]  real_datadir  resolved datadir, without trailing separator
@param[out] rel           path relative to the datadir, "." for the datadir
@return false if the path cannot be resolved or leaves the datadir */
static bool snapshot_path_in_datadir(const std::string &path,
                                     const std::string &real_datadir,
                                     std::string *rel) {
  const std::string full =
      (!path.empty() && path[0] == '/') ? path : real_datadir + "/" + path;

  char resolved[PATH_MAX];
  if (realpath(full.c_str(), resolved) == nullptr) {
    return false;
  }

  const std::string real = resolved;
  if (real == real_datadir) {
    *rel = ".";
    return true;
  }
  if (real.size() > real_datadir.size() &&
      real.compare(0, real_datadir.size(), real_datadir) == 0 &&
      real[real_datadir.size()] == '/') {
    *rel = real.substr(real_datadir.size() + 1);
    return true;
  }
  return false;
}

/** The preflight checks of a snapshot backup. They run after the
tablespaces are loaded and before the RocksDB checkpoint is created, so a
refusal costs nothing.
@param[out] error  why the backup is refused
@return false if the backup is refused */
static bool snapshot_preflight(std::string *error) {
  char resolved[PATH_MAX];
  if (realpath(mysql_real_data_home, resolved) == nullptr) {
    *error = std::string("cannot resolve the datadir '") +
             mysql_real_data_home + "': " + strerror(errno);
    return false;
  }
  const std::string real_datadir = resolved;
  std::string rel;

  /* Torn pages in the snapshot are repaired from the doublewrite files.
  DETECT_AND_RECOVER is the same as ON. */
  const std::string doublewrite =
      snapshot_server_value("SELECT @@GLOBAL.innodb_doublewrite");
  if (strcasecmp(doublewrite.c_str(), "ON") != 0 &&
      strcasecmp(doublewrite.c_str(), "1") != 0 &&
      strcasecmp(doublewrite.c_str(), "DETECT_AND_RECOVER") != 0) {
    *error = "innodb_doublewrite is " + doublewrite +
             ". A snapshot can hold torn pages, which can only be repaired "
             "with innodb_doublewrite=ON.";
    return false;
  }

  /* Every tablespace file must be on the snapshotted volume. */
  std::string outside;
  Fil_iterator::for_each_file([&](fil_node_t *file) {
    if (outside.empty() &&
        !snapshot_path_in_datadir(file->name, real_datadir, &rel)) {
      outside = file->name;
    }
    return DB_SUCCESS;
  });
  if (!outside.empty()) {
    *error = "tablespace file '" + outside +
             "' is outside the datadir. A snapshot of the data volume would "
             "not contain it.";
    return false;
  }

  /* The server puts a relative doublewrite directory under the datadir,
  with a # in front unless it starts with # or a dot. */
  std::string dblwr_dir = snapshot_server_value(
      "SELECT IFNULL(@@GLOBAL.innodb_doublewrite_dir, '')");
  if (dblwr_dir.empty()) {
    dblwr_dir = ".";
  } else if (dblwr_dir[0] != '/' && dblwr_dir[0] != '#' &&
             dblwr_dir[0] != '.') {
    dblwr_dir.insert(0, "#");
  }

  std::string data_home_rel;
  const struct {
    const char *name;
    std::string value;
    std::string *rel;
  } dirs[] = {
      {"innodb_data_home_dir",
       snapshot_server_value(
           "SELECT IFNULL(@@GLOBAL.innodb_data_home_dir, '')"),
       &data_home_rel},
      {"innodb_undo_directory",
       snapshot_server_value(
           "SELECT IFNULL(@@GLOBAL.innodb_undo_directory, '')"),
       &xb_snapshot_undo_dir_rel},
      {"innodb_doublewrite_dir", dblwr_dir, &xb_snapshot_doublewrite_dir_rel},
  };
  for (const auto &dir : dirs) {
    const std::string value = dir.value.empty() ? "." : dir.value;
    if (!snapshot_path_in_datadir(value, real_datadir, dir.rel)) {
      *error = std::string(dir.name) + " '" + value +
               "' is not inside the datadir. A snapshot of the data volume "
               "would not contain it.";
      return false;
    }
  }

  /* --prepare looks for the system tablespace in the directory it is given.
  The undo and doublewrite directories may be subdirectories; they are
  recorded in backup-my.cnf. */
  if (data_home_rel != ".") {
    *error = "innodb_data_home_dir is the subdirectory '" + data_home_rel +
             "' of the datadir. Snapshot backups need the system tablespace "
             "in the datadir itself.";
    return false;
  }

  if (have_rocksdb && opt_rocksdb_datadir != nullptr &&
      !snapshot_path_in_datadir(opt_rocksdb_datadir, real_datadir, &rel)) {
    *error = std::string("rocksdb_datadir '") + opt_rocksdb_datadir +
             "' is not inside the datadir. A snapshot of the data volume "
             "would not contain it.";
    return false;
  }

  /* Tables of non-transactional engines cannot be brought to the
  consistency point by redo. */
  {
    MYSQL_RES *result = xb_mysql_query(
        main_conn(),
        "SELECT CONCAT(table_schema, '.', table_name, ' (', engine, ')') "
        "FROM information_schema.tables "
        "WHERE table_type = 'BASE TABLE' "
        "AND engine NOT IN ('InnoDB', 'ROCKSDB') "
        "AND table_schema NOT IN ('mysql', 'information_schema', "
        "'performance_schema', 'sys') "
        "LIMIT 11",
        true);
    std::string tables;
    int n = 0;
    while (MYSQL_ROW row = mysql_fetch_row(result)) {
      if (++n > 10) {
        tables += ", ...";
        break;
      }
      tables += (tables.empty() ? "" : ", ") + std::string(row[0]);
    }
    mysql_free_result(result);

    if (n > 0) {
      *error =
          "snapshot backups support only InnoDB and MyRocks tables. "
          "Tables in other engines: " +
          tables;
      return false;
    }
  }

  struct stat datadir_stat;
  if (stat(real_datadir.c_str(), &datadir_stat) != 0) {
    *error = "cannot stat the datadir: " + std::string(strerror(errno));
    return false;
  }

  /* The stash is written after the snapshot, so the snapshot never has it.
  On the snapshotted volume it would be lost with the volume. */
  if (opt_snapshot_mode == SNAPSHOT_MODE_KEEP && !xtrabackup_stream) {
    struct stat target_stat;
    if (stat(xtrabackup_target_dir, &target_stat) == 0 &&
        target_stat.st_dev == datadir_stat.st_dev) {
      *error = std::string("--target-dir '") + xtrabackup_target_dir +
               "' is on the same device as the datadir. In keep mode the "
               "files xtrabackup writes must not be on the volume that is "
               "snapshotted. Use another volume or --stream.";
      return false;
    }
  }

  /* Warnings */
  const std::string flush_method =
      snapshot_server_value("SELECT @@GLOBAL.innodb_flush_method");
  if (strcasecmp(flush_method.c_str(), "O_DIRECT_NO_FSYNC") == 0) {
    xb::warn() << "innodb_flush_method is O_DIRECT_NO_FSYNC: the size of a "
                  "data file that was being extended may not be durable at "
                  "the instant of the snapshot.";
  }

  if (DIR *dir = opendir(real_datadir.c_str())) {
    while (struct dirent *entry = readdir(dir)) {
      if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
        continue;
      }
      const std::string path = real_datadir + "/" + entry->d_name;
      struct stat st;
      if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode) &&
          st.st_dev != datadir_stat.st_dev) {
        xb::warn() << "'" << path
                   << "' is on another device than the datadir. A snapshot "
                      "of one volume does not contain it.";
        break;
      }
    }
    closedir(dir);
  }

  return true;
}

/** The abort path of a failed hand-off: stop the redo copier, remove the
RocksDB checkpoint and release the DDL lock by closing the connections.
The failure has already been reported to the snapshot taker.
@param[in,out]  context         backup context
@param[in]      has_checkpoint  true if the RocksDB checkpoint was created */
static void snapshot_backup_abort(Backup_context &context,
                                  bool has_checkpoint) {
  context.redo_mgr->abort();

  if (has_checkpoint) {
    context.myrocks_checkpoint.remove();
    context.myrocks_checkpoint.enable_file_deletions();
  }

  xb::close_connections();
}

bool xb_snapshot_backup_handoff(Backup_context &context) {
  ut_a(xb_snapshot_backup());
  ut_a(snapshot_handoff == nullptr);

  auto transport = snapshot_transport_create();
  if (transport == nullptr) {
    return false;
  }

  snapshot_handoff = new Snapshot_handoff(std::move(transport));
  atexit(snapshot_backup_at_exit);

  std::string preflight_error;
  if (!snapshot_preflight(&preflight_error)) {
    snapshot_handoff->fail(Snapshot_fail_reason::PREFLIGHT, preflight_error);
    snapshot_backup_abort(context, false);
    return false;
  }

  /* The checkpoint must exist before the snapshot is taken, so that the
  snapshot contains a consistent copy of the RocksDB files. File deletions
  stay disabled until the WAL has been copied. */
  if (have_rocksdb) {
    context.myrocks_checkpoint.create(main_conn(), true);
  }

  Handoff_info info;
  info.backup_id = get_backup_uuid(main_conn());
  info.mode = opt_snapshot_mode;
  info.from_lsn = context.redo_mgr->get_start_checkpoint_lsn();
  info.timeout = opt_snapshot_timeout;
  info.datadir = mysql_real_data_home;
  Redo_Log_Data_Manager *redo_mgr = context.redo_mgr;
  info.redo_failed = [redo_mgr]() { return redo_mgr->is_error(); };

  if (!snapshot_handoff->handoff(info)) {
    snapshot_backup_abort(context, have_rocksdb);
    return false;
  }

  return true;
}

bool xb_snapshot_backup_write_info(const Backup_context &context) {
  ut_a(snapshot_handoff != nullptr);
  ut_a(snapshot_handoff->state() == Snapshot_state::FINISHING);

  Snapshot_info info;
  info.mode = opt_snapshot_mode;
  info.backup_uuid = snapshot_handoff->info().backup_id;
  info.snapshot_id = snapshot_handoff->result().snapshot_id;
  info.transport = snapshot_handoff->transport_name();
  info.from_lsn = snapshot_handoff->info().from_lsn;
  info.lsn_end = log_status.lsn;
  info.ready_time = snapshot_handoff->ready_time();
  info.done_time = snapshot_handoff->done_time();
  info.datadir = snapshot_handoff->info().datadir;
  if (have_rocksdb) {
    info.rocksdb_checkpoint = context.myrocks_checkpoint.dir();
  }
  info.metadata = snapshot_handoff->result().metadata;

  const std::string text = info.serialize();
  return backup_file_print(XTRABACKUP_SNAPSHOT_INFO, text.c_str(), text.size());
}

std::string xb_snapshot_backup_id() {
  if (snapshot_handoff == nullptr) {
    return "";
  }
  return snapshot_handoff->result().snapshot_id;
}

void xb_snapshot_backup_done() {
  ut_a(snapshot_handoff != nullptr);

  Finish_info info;
  info.lsn_end = log_status.lsn;
  info.binlog_file = log_status.filename;
  info.binlog_pos = log_status.position;
  info.gtid_executed = log_status.gtid_executed;

  snapshot_handoff->done(info);
}

void xb_snapshot_backup_summary() {
  ut_a(snapshot_handoff != nullptr);

  char accepted[32];
  const time_t done_time = snapshot_handoff->done_time();
  struct tm tm_utc;
  gmtime_r(&done_time, &tm_utc);
  strftime(accepted, sizeof(accepted), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);

  /* xtrabackup has only the word of the snapshot taker for it. */
  xb::info() << "Snapshot backup: the data files are in snapshot '"
             << snapshot_handoff->result().snapshot_id << "', reported at "
             << accepted << " (transport " << snapshot_handoff->transport_name()
             << "). They are not in the files xtrabackup wrote. A restore "
                "needs both.";
}
