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

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <chrono>
#include <cstring>
#include <vector>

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

bool Snapshot_handoff::done(Finish_info info) {
  ut_a(m_state == Snapshot_state::FINISHING);

  if (m_info.mode == SNAPSHOT_MODE_KEEP &&
      !m_transport->wait_complete(m_result)) {
    fail(m_transport->last_reason(), m_transport->last_message());
    return false;
  }

  info.backup_id = m_info.backup_id;
  info.snapshot_id = m_result.snapshot_id;
  info.reason = Snapshot_fail_reason::NONE;

  m_state = Snapshot_state::DONE;
  m_transport->finish(true, info);
  return true;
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

/** Process group of the snapshot command that is running, 0 if none. Read
by the signal handler. */
static volatile sig_atomic_t snapshot_child_pgid = 0;

/** Control fd on which the signal handler reports the failure, -1 if
none or if the final outcome has been sent. */
static volatile sig_atomic_t snapshot_signal_fd = -1;

/** The line the signal handler sends on the control fd. */
static const char snapshot_signal_line[] =
    "{\"v\":1,\"state\":\"failed\",\"reason\":\"aborted\","
    "\"message\":\"xtrabackup was interrupted by a signal\"}\n";

/** SIGTERM and SIGINT during a snapshot backup: same as an abort. Kill the
process group of a running snapshot command, tell the peer on the control
fd and leave at once. The server releases the DDL lock and the RocksDB
checkpoint when the connection drops. Only async-signal-safe calls are
allowed here. */
static void snapshot_signal_handler(int) {
  const pid_t pgid = snapshot_child_pgid;
  if (pgid > 0) {
    kill(-pgid, SIGKILL);
  }
  const int fd = snapshot_signal_fd;
  if (fd >= 0) {
    send(fd, snapshot_signal_line, sizeof(snapshot_signal_line) - 1,
         MSG_NOSIGNAL | MSG_DONTWAIT);
  }
  _exit(EXIT_FAILURE);
}

/** Install the handler for SIGTERM and SIGINT. */
static void snapshot_install_signal_handler() {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = snapshot_signal_handler;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGTERM, &sa, nullptr);
  sigaction(SIGINT, &sa, nullptr);
}

/** Most output a snapshot command may print, in bytes. */
static constexpr size_t SNAPSHOT_COMMAND_OUTPUT_MAX = 64 * 1024;
/** Seconds between SIGTERM and SIGKILL when a command is stopped. */
static constexpr int SNAPSHOT_COMMAND_KILL_GRACE = 5;

/** Runs one snapshot command: no shell, no arguments, its own process
group, standard output captured, bounded by a timeout. */
class Snapshot_command {
 public:
  /** Constructor.
  @param[in]  path  absolute path of the program
  @param[in]  env   NAME=value strings added to the environment */
  Snapshot_command(const std::string &path, const std::vector<std::string> &env)
      : m_path(path), m_env(env) {}

  /** Run the command and wait for it.
  @param[in]  timeout      seconds to wait, 0 for no limit
  @param[in]  redo_failed  polled during the wait; may be empty
  @param[out] output       what the command printed on standard output
  @return true if the command exited with status 0 */
  [[nodiscard]] bool run(unsigned timeout,
                         const std::function<bool()> &redo_failed,
                         std::string *output);

  /** @return why run() failed */
  Snapshot_fail_reason reason() const { return m_reason; }

  /** @return text for the failure of run() */
  const std::string &message() const { return m_message; }

 private:
  /** Record a failure.
  @param[in]  reason   reason code
  @param[in]  message  text
  @return false */
  bool fail(Snapshot_fail_reason reason, const std::string &message) {
    m_reason = reason;
    m_message = "'" + m_path + "' " + message;
    return false;
  }

  /** Stop the command: SIGTERM to its process group, a grace period, then
  SIGKILL. Always reaps the child. */
  void stop();

  /** Check the conditions that end the wait early.
  @param[in]  redo_failed  redo copier check; may be empty
  @return false, after stopping the command, if the wait is over */
  [[nodiscard]] bool keep_waiting(const std::function<bool()> &redo_failed);

  /** Program to run. */
  std::string m_path;
  /** Additions to the environment. */
  std::vector<std::string> m_env;
  /** Child process, also its process group. */
  pid_t m_pid{-1};
  /** True if the child has been reaped. */
  bool m_reaped{false};
  /** Exit status from waitpid(). */
  int m_status{0};
  /** When the wait ends; meaningful if m_has_deadline. */
  std::chrono::steady_clock::time_point m_deadline;
  /** False if there is no timeout. */
  bool m_has_deadline{false};
  /** Reason of the failure. */
  Snapshot_fail_reason m_reason{Snapshot_fail_reason::NONE};
  /** Text of the failure. */
  std::string m_message;
};

void Snapshot_command::stop() {
  if (m_reaped || m_pid <= 0) {
    return;
  }

  kill(-m_pid, SIGTERM);
  for (int i = 0; i < SNAPSHOT_COMMAND_KILL_GRACE * 10; i++) {
    if (waitpid(m_pid, &m_status, WNOHANG) == m_pid) {
      m_reaped = true;
      break;
    }
    usleep(100000);
  }

  /* Whatever is left of the group, including children of a command that
  has already exited. */
  kill(-m_pid, SIGKILL);
  if (!m_reaped) {
    while (waitpid(m_pid, &m_status, 0) < 0 && errno == EINTR) {
    }
    m_reaped = true;
  }
}

bool Snapshot_command::keep_waiting(const std::function<bool()> &redo_failed) {
  if (m_has_deadline && std::chrono::steady_clock::now() >= m_deadline) {
    stop();
    return fail(Snapshot_fail_reason::TIMEOUT, "did not finish in time");
  }
  if (redo_failed && redo_failed()) {
    stop();
    return fail(Snapshot_fail_reason::REDO_COPY,
                "was stopped because log copying failed");
  }
  return true;
}

bool Snapshot_command::run(unsigned timeout,
                           const std::function<bool()> &redo_failed,
                           std::string *output) {
  output->clear();
  m_has_deadline = timeout > 0;
  m_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout);

  /* Build everything the child needs before fork(): this process has
  other threads, so the child may only make async-signal-safe calls. */
  std::vector<std::string> names;
  for (const auto &entry : m_env) {
    names.push_back(entry.substr(0, entry.find('=') + 1));
  }
  std::vector<char *> envp;
  for (char **e = environ; e != nullptr && *e != nullptr; e++) {
    bool replaced = false;
    for (const auto &name : names) {
      if (strncmp(*e, name.c_str(), name.size()) == 0) {
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      envp.push_back(*e);
    }
  }
  for (auto &entry : m_env) {
    envp.push_back(entry.data());
  }
  envp.push_back(nullptr);

  char *const argv[] = {m_path.data(), nullptr};

  const int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
  int fds[2];
  if (devnull < 0 || pipe2(fds, O_CLOEXEC) != 0) {
    const std::string error = strerror(errno);
    if (devnull >= 0) close(devnull);
    return fail(Snapshot_fail_reason::IO, "cannot be started: " + error);
  }

  m_pid = fork();
  if (m_pid < 0) {
    const std::string error = strerror(errno);
    close(devnull);
    close(fds[0]);
    close(fds[1]);
    return fail(Snapshot_fail_reason::IO, "cannot be started: " + error);
  }

  if (m_pid == 0) {
    /* Child. New process group, so that the command and everything it
    starts can be stopped together. */
    setpgid(0, 0);

    dup2(devnull, STDIN_FILENO);
    dup2(fds[1], STDOUT_FILENO);
    /* stderr is inherited and lands in the xtrabackup log. Nothing else
    is: not the server connections, not the control fd. */
#ifdef SYS_close_range
    if (syscall(SYS_close_range, 3U, ~0U, 0U) != 0)
#endif
    {
      const long max_fd = sysconf(_SC_OPEN_MAX);
      for (int fd = 3; fd < max_fd; fd++) {
        close(fd);
      }
    }

    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
    sigset_t mask;
    sigemptyset(&mask);
    sigprocmask(SIG_SETMASK, &mask, nullptr);

    execve(m_path.c_str(), argv, envp.data());
    _exit(127);
  }

  /* Parent. Set the group here too, in case the child has not run yet. */
  setpgid(m_pid, m_pid);
  snapshot_child_pgid = m_pid;
  close(devnull);
  close(fds[1]);

  bool ok = true;
  bool eof = false;

  while (ok && !eof) {
    struct pollfd pfd = {fds[0], POLLIN, 0};
    const int n = poll(&pfd, 1, 1000);

    if (n < 0 && errno != EINTR) {
      stop();
      ok = fail(Snapshot_fail_reason::IO,
                std::string("poll failed: ") + strerror(errno));
      break;
    }

    if (n > 0) {
      char buf[4096];
      const ssize_t len = read(fds[0], buf, sizeof(buf));
      if (len < 0 && errno != EINTR) {
        stop();
        ok = fail(Snapshot_fail_reason::IO,
                  std::string("read failed: ") + strerror(errno));
        break;
      }
      if (len == 0) {
        eof = true;
      } else if (len > 0) {
        output->append(buf, len);
        if (output->size() > SNAPSHOT_COMMAND_OUTPUT_MAX) {
          stop();
          ok = fail(Snapshot_fail_reason::PROTOCOL,
                    "printed more than 64 KiB of output");
          break;
        }
      }
    }

    ok = keep_waiting(redo_failed);
  }

  close(fds[0]);

  /* The command may close its output and keep running. */
  while (ok && !m_reaped) {
    const pid_t waited = waitpid(m_pid, &m_status, WNOHANG);
    if (waited == m_pid) {
      m_reaped = true;
      break;
    }
    if (waited < 0 && errno != EINTR) {
      m_reaped = true;
      ok = fail(Snapshot_fail_reason::IO,
                std::string("waitpid failed: ") + strerror(errno));
      break;
    }
    usleep(50000);
    ok = keep_waiting(redo_failed);
  }

  snapshot_child_pgid = 0;

  if (!ok) {
    return false;
  }

  if (WIFSIGNALED(m_status)) {
    return fail(Snapshot_fail_reason::PEER_LOST,
                "was killed by signal " + std::to_string(WTERMSIG(m_status)));
  }
  if (!WIFEXITED(m_status) || WEXITSTATUS(m_status) != 0) {
    return fail(Snapshot_fail_reason::ABORTED,
                "exited with status " + std::to_string(WEXITSTATUS(m_status)));
  }
  return true;
}

/** Split the output of a command into its non-empty lines.
@param[in]  output  standard output of the command
@return the lines, without their newline */
static std::vector<std::string> snapshot_output_lines(
    const std::string &output) {
  std::vector<std::string> lines;
  size_t start = 0;

  while (start < output.size()) {
    size_t end = output.find('\n', start);
    if (end == std::string::npos) {
      end = output.size();
    }
    if (end > start) {
      lines.push_back(output.substr(start, end - start));
    }
    start = end + 1;
  }
  return lines;
}

/** Transport B: --snapshot-command. xtrabackup runs a program of the user
at the hand-off; its exit status stands in for done or abort and its last
line of output is the snapshot ID. */
class Snapshot_transport_command : public Snapshot_transport {
 public:
  const char *name() const override { return "command"; }

  bool handoff(const Handoff_info &info, Snapshot_result *out) override {
    m_env = {
        "PXB_BACKUP_ID=" + info.backup_id, "PXB_DATADIR=" + info.datadir,
        std::string("PXB_SNAPSHOT_MODE=") + xb_snapshot_mode_name(info.mode)};
    m_mode = info.mode;
    m_timeout = info.timeout;

    std::string output;
    Snapshot_command command(opt_snapshot_command, m_env);
    if (!command.run(info.timeout, info.redo_failed, &output)) {
      return fail(command.reason(), "--snapshot-command " + command.message());
    }

    /* Lines of the form key=value are metadata; the last line is the
    snapshot ID. Anything else is refused, never skipped. */
    const auto lines = snapshot_output_lines(output);
    if (lines.empty()) {
      return fail(Snapshot_fail_reason::PROTOCOL,
                  "--snapshot-command printed no snapshot ID");
    }

    for (size_t i = 0; i + 1 < lines.size(); i++) {
      const size_t eq = lines[i].find('=');
      if (eq == std::string::npos) {
        return fail(Snapshot_fail_reason::PROTOCOL,
                    "--snapshot-command printed a line that is neither "
                    "key=value nor the last line");
      }
      std::string error;
      if (!snapshot_metadata_add(out, lines[i].substr(0, eq),
                                 lines[i].substr(eq + 1), &error)) {
        return fail(Snapshot_fail_reason::PROTOCOL,
                    "--snapshot-command: " + error);
      }
    }

    if (!snapshot_id_is_valid(lines.back())) {
      return fail(Snapshot_fail_reason::PROTOCOL,
                  "--snapshot-command printed an invalid snapshot ID");
    }

    out->snapshot_id = lines.back();
    m_env.push_back("PXB_SNAPSHOT_ID=" + out->snapshot_id);
    return true;
  }

  bool mount(const Snapshot_result &, std::string *path) override {
    if (opt_snapshot_mount_command == nullptr) {
      return fail(Snapshot_fail_reason::PROTOCOL,
                  "--snapshot-mode=export needs --snapshot-mount-command");
    }

    std::string output;
    Snapshot_command command(opt_snapshot_mount_command, m_env);
    if (!command.run(m_timeout, nullptr, &output)) {
      return fail(command.reason(),
                  "--snapshot-mount-command " + command.message());
    }

    const auto lines = snapshot_output_lines(output);
    if (lines.size() != 1) {
      return fail(Snapshot_fail_reason::PROTOCOL,
                  "--snapshot-mount-command must print exactly one line, "
                  "the path of the data directory in the snapshot");
    }
    *path = lines.back();
    return true;
  }

  bool wait_complete(const Snapshot_result &) override {
    if (opt_snapshot_wait_command == nullptr) {
      return true;
    }

    xb::info() << "Waiting for the snapshot to complete: running "
               << opt_snapshot_wait_command;

    std::string output;
    Snapshot_command command(opt_snapshot_wait_command, m_env);
    if (!command.run(0, nullptr, &output)) {
      return fail(command.reason(),
                  "--snapshot-wait-command " + command.message());
    }
    return true;
  }

  void finish(bool ok, const Finish_info &info) override {
    /* The delete command runs after a verified export, and after a failure
    that left a snapshot behind. */
    const bool remove_snapshot = opt_snapshot_delete_command != nullptr &&
                                 !info.snapshot_id.empty() &&
                                 (!ok || m_mode == SNAPSHOT_MODE_EXPORT);

    if (!remove_snapshot) {
      return;
    }

    xb::info() << "Deleting snapshot '" << info.snapshot_id << "': running "
               << opt_snapshot_delete_command;

    std::string output;
    Snapshot_command command(opt_snapshot_delete_command, m_env);
    if (!command.run(m_timeout, nullptr, &output)) {
      xb::warn() << "--snapshot-delete-command " << command.message()
                 << ". Snapshot '" << info.snapshot_id
                 << "' may have to be deleted by hand.";
    }
  }

 private:
  /** Environment additions for the commands. */
  std::vector<std::string> m_env;
  /** keep or export. */
  snapshot_mode_t m_mode{SNAPSHOT_MODE_NONE};
  /** Hand-off timeout, also the limit of the mount and delete commands. */
  unsigned m_timeout{0};
};

/** Longest line on the control fd, in bytes, newline included. */
static constexpr size_t SNAPSHOT_FD_LINE_MAX = 4096;

bool snapshot_control_fd_check(int fd, std::string *error) {
  struct stat st;
  if (fstat(fd, &st) != 0) {
    *error = std::string("is not an open file descriptor: ") + strerror(errno);
    return false;
  }
  if (!S_ISSOCK(st.st_mode)) {
    *error = "is not a socket";
    return false;
  }

  int type = 0;
  socklen_t len = sizeof(type);
  if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) != 0 ||
      type != SOCK_STREAM) {
    *error = "is not a stream socket";
    return false;
  }

  struct sockaddr_storage peer;
  socklen_t peer_len = sizeof(peer);
  if (getpeername(fd, reinterpret_cast<struct sockaddr *>(&peer), &peer_len) !=
      0) {
    *error = "is not a connected socket";
    return false;
  }
  return true;
}

/** Quote a string for a JSON line.
@param[in]  value  string
@return the string in double quotes, with JSON escapes */
static std::string snapshot_json_string(const std::string &value) {
  std::string out = "\"";
  for (unsigned char c : value) {
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += "\"";
  return out;
}

/** Transport A: --snapshot-control-fd. The parent process, for example the
sidecar of the Kubernetes operator, passes one end of a socketpair.
xtrabackup writes JSON status lines on it and reads plain commands. It
executes nothing that it reads. */
class Snapshot_transport_fd : public Snapshot_transport {
 public:
  /** Constructor.
  @param[in]  fd  connected stream socket, already validated */
  explicit Snapshot_transport_fd(int fd) : m_fd(fd) {
    const int flags = fcntl(m_fd, F_GETFD);
    if (flags >= 0) {
      fcntl(m_fd, F_SETFD, flags | FD_CLOEXEC);
    }
    snapshot_signal_fd = m_fd;
  }

  const char *name() const override { return "control-fd"; }

  bool handoff(const Handoff_info &info, Snapshot_result *out) override {
    m_redo_failed = info.redo_failed;
    m_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(info.timeout);

    /* Step 1: ready */
    std::string line = "{\"v\":1,\"state\":\"ready\",\"backup_id\":" +
                       snapshot_json_string(info.backup_id) + ",\"mode\":" +
                       snapshot_json_string(xb_snapshot_mode_name(info.mode)) +
                       ",\"from_lsn\":" + std::to_string(info.from_lsn) +
                       ",\"timeout\":" + std::to_string(info.timeout) + "}";
    if (!send_line(line)) {
      return false;
    }

    /* Steps 2 and 3: zero or more "meta key=value", then "done id" or
    "abort". Nothing else is accepted in this state. */
    while (true) {
      if (!read_line(&line)) {
        return false;
      }

      if (line == "abort") {
        return fail(Snapshot_fail_reason::ABORTED, "the peer sent abort");
      }

      if (line.compare(0, 5, "meta ") == 0) {
        const size_t eq = line.find('=', 5);
        if (eq == std::string::npos) {
          return fail(Snapshot_fail_reason::PROTOCOL,
                      "malformed meta line on the control fd");
        }
        std::string error;
        if (!snapshot_metadata_add(out, line.substr(5, eq - 5),
                                   line.substr(eq + 1), &error)) {
          return fail(Snapshot_fail_reason::PROTOCOL, error);
        }
        continue;
      }

      if (line.compare(0, 5, "done ") == 0) {
        const std::string id = line.substr(5);
        if (!snapshot_id_is_valid(id)) {
          return fail(Snapshot_fail_reason::PROTOCOL,
                      "invalid snapshot ID on the control fd");
        }
        out->snapshot_id = id;
        break;
      }

      return fail(Snapshot_fail_reason::PROTOCOL,
                  "unexpected line on the control fd while waiting for the "
                  "snapshot");
    }

    /* Step 4: finishing */
    return send_line("{\"v\":1,\"state\":\"finishing\",\"snapshot_id\":" +
                     snapshot_json_string(out->snapshot_id) + "}");
  }

  bool mount(const Snapshot_result &, std::string *) override {
    return fail(Snapshot_fail_reason::PROTOCOL,
                "--snapshot-mode=export is not available with "
                "--snapshot-control-fd");
  }

  void finish(bool ok, const Finish_info &info) override {
    std::string line;

    if (ok) {
      line = "{\"v\":1,\"state\":\"done\",\"backup_id\":" +
             snapshot_json_string(info.backup_id) +
             ",\"snapshot_id\":" + snapshot_json_string(info.snapshot_id) +
             ",\"lsn_end\":" + std::to_string(info.lsn_end) +
             ",\"binlog_file\":" + snapshot_json_string(info.binlog_file) +
             ",\"binlog_pos\":" + std::to_string(info.binlog_pos) +
             ",\"gtid_executed\":" + snapshot_json_string(info.gtid_executed) +
             "}";
    } else {
      line = "{\"v\":1,\"state\":\"failed\",\"reason\":" +
             snapshot_json_string(snapshot_fail_reason_code(info.reason)) +
             ",\"message\":" + snapshot_json_string(info.message) + "}";
    }

    /* The outcome is final: the signal handler must not report again. */
    snapshot_signal_fd = -1;

    /* Best effort: the peer may be gone, which is what failed in the first
    place for some reasons. */
    Snapshot_fail_reason reason = last_reason();
    std::string message = last_message();
    if (!send_line(line)) {
      xb::warn() << "Could not report the outcome on the control fd: "
                 << last_message();
    }
    fail(reason, message);
  }

 private:
  /** Send one line. The newline is added here.
  @param[in]  line  line without newline
  @return false if the peer is gone */
  bool send_line(const std::string &line) {
    const std::string data = line + "\n";
    size_t sent = 0;

    while (sent < data.size()) {
      const ssize_t n =
          send(m_fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        return fail(
            Snapshot_fail_reason::PEER_LOST,
            std::string("cannot write to the control fd: ") + strerror(errno));
      }
      sent += n;
    }
    return true;
  }

  /** Read one line, waiting until the hand-off deadline. EOF, a read
  error, an over-long line and a failing redo copier all end the wait.
  @param[out] line  line without newline
  @return false if no line was read; the reason is recorded */
  bool read_line(std::string *line) {
    while (true) {
      const size_t nl = m_buffer.find('\n');
      if (nl != std::string::npos) {
        *line = m_buffer.substr(0, nl);
        m_buffer.erase(0, nl + 1);
        if (nl + 1 > SNAPSHOT_FD_LINE_MAX) {
          return fail(Snapshot_fail_reason::PROTOCOL,
                      "line longer than 4096 bytes on the control fd");
        }
        return true;
      }
      if (m_buffer.size() >= SNAPSHOT_FD_LINE_MAX) {
        return fail(Snapshot_fail_reason::PROTOCOL,
                    "line longer than 4096 bytes on the control fd");
      }

      const auto now = std::chrono::steady_clock::now();
      if (now >= m_deadline) {
        return fail(Snapshot_fail_reason::TIMEOUT,
                    "no answer on the control fd within --snapshot-timeout");
      }
      if (m_redo_failed && m_redo_failed()) {
        return fail(Snapshot_fail_reason::REDO_COPY, "log copying failed");
      }

      /* Wake up every second to check the redo copier. */
      const auto remaining =
          std::chrono::duration_cast<std::chrono::milliseconds>(m_deadline -
                                                                now)
              .count();
      struct pollfd pfd = {m_fd, POLLIN, 0};
      const int n =
          poll(&pfd, 1, static_cast<int>(std::min<long long>(remaining, 1000)));

      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        return fail(
            Snapshot_fail_reason::PEER_LOST,
            std::string("poll on the control fd failed: ") + strerror(errno));
      }
      if (n == 0) {
        continue;
      }

      char buf[SNAPSHOT_FD_LINE_MAX];
      const ssize_t len = recv(m_fd, buf, sizeof(buf), 0);
      if (len < 0) {
        if (errno == EINTR) {
          continue;
        }
        return fail(
            Snapshot_fail_reason::PEER_LOST,
            std::string("cannot read from the control fd: ") + strerror(errno));
      }
      if (len == 0) {
        return fail(Snapshot_fail_reason::PEER_LOST,
                    "the peer closed the control fd");
      }
      m_buffer.append(buf, len);
    }
  }

  /** The control socket. */
  int m_fd;
  /** Bytes read and not yet returned as a line. */
  std::string m_buffer;
  /** End of the current wait. */
  std::chrono::steady_clock::time_point m_deadline;
  /** Redo copier check, polled during a wait. */
  std::function<bool()> m_redo_failed;
};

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

  snapshot_install_signal_handler();

  if (opt_snapshot_command != nullptr) {
    return std::make_unique<Snapshot_transport_command>();
  }

  if (opt_snapshot_control_fd >= 0) {
    return std::make_unique<Snapshot_transport_fd>(opt_snapshot_control_fd);
  }

  xb::error() << "No snapshot transport is available.";
  return nullptr;
}
