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

#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <set>
#include <vector>

#include <my_alloc.h>
#include <my_default.h>
#include <my_sys.h>

#include <fil0fil.h>
#include <sql/mysqld.h>

#include "backup_conn.h"
#include "backup_mysql.h"
#include "redo_log.h"
#include "snapshot_handoff.h"
#include "xb0xb.h"
#include "xtrabackup.h"

snapshot_mode_t opt_snapshot_mode = SNAPSHOT_MODE_NONE;
int opt_snapshot_control_fd = -1;
char *opt_snapshot_command = nullptr;
uint opt_snapshot_timeout = SNAPSHOT_TIMEOUT_DEFAULT;
char *opt_snapshot_mount_command = nullptr;
char *opt_snapshot_delete_command = nullptr;
char *opt_snapshot_wait_command = nullptr;

bool xb_snapshot_parse_mode(const char *argument, snapshot_mode_t *mode) {
  if (argument == nullptr) {
    return false;
  }
  if (strcasecmp(argument, "keep") == 0) {
    *mode = SNAPSHOT_MODE_KEEP;
    return true;
  }
  if (strcasecmp(argument, "export") == 0) {
    *mode = SNAPSHOT_MODE_EXPORT;
    return true;
  }
  return false;
}

const char *xb_snapshot_mode_name(snapshot_mode_t mode) {
  switch (mode) {
    case SNAPSHOT_MODE_KEEP:
      return "keep";
    case SNAPSHOT_MODE_EXPORT:
      return "export";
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
static const char *const snapshot_command_options[] = {
    "snapshot-command", "snapshot-mount-command", "snapshot-delete-command",
    "snapshot-wait-command"};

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

bool xb_snapshot_backup_done() {
  ut_a(snapshot_handoff != nullptr);

  Finish_info info;
  info.lsn_end = log_status.lsn;
  info.binlog_file = log_status.filename;
  info.binlog_pos = log_status.position;
  info.gtid_executed = log_status.gtid_executed;

  return snapshot_handoff->done(info);
}
