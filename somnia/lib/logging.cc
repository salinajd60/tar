#include "somnia/lib/logging.h"
#include "somnia/lib/common.h"

#include <poll.h>
#include <signal.h>
#include <spdlog/pattern_formatter.h>
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_sinks.h>
#include <sys/inotify.h>
#include <sys/prctl.h>
#include <sys/stat.h>

namespace somnia {

// Truncates massive log lines.
class SpdlogTruncatingFormatter : public spdlog::formatter {
public:
  SpdlogTruncatingFormatter(std::unique_ptr<spdlog::formatter> base_formatter,
                            std::size_t max_line_length)
  : base_formatter(std::move(base_formatter)), max_line_length{max_line_length} {
    // Set an appropriate truncation message for the line length limit.
    constexpr std::string_view kBaseTruncationMessage = "[...truncated at {}{}]";
    if (max_line_length < 1024) {
      truncation_message = fmt::format(kBaseTruncationMessage, max_line_length, "B");
    } else if (max_line_length < 1024 * 1024) {
      truncation_message = fmt::format(kBaseTruncationMessage, max_line_length >> 10, "KB");
    } else {
      truncation_message = fmt::format(kBaseTruncationMessage, max_line_length >> 20, "MB");
    }
  }

  void format(const spdlog::details::log_msg& msg, spdlog::memory_buf_t& dest) override {
    if (false && msg.payload.size() > max_line_length) {
      spdlog::memory_buf_t truncated;
      truncated.append(msg.payload.begin(), msg.payload.begin() + max_line_length);
      truncated.append(truncation_message);

      spdlog::details::log_msg truncated_msg = msg;
      truncated_msg.payload = spdlog::string_view_t(truncated.data(), truncated.size());
      base_formatter->format(truncated_msg, dest);
    } else {
      base_formatter->format(msg, dest);
    }
  }

  std::unique_ptr<spdlog::formatter> clone() const override {
    return std::make_unique<SpdlogTruncatingFormatter>(base_formatter->clone(), max_line_length);
  }

private:
  std::unique_ptr<spdlog::formatter> base_formatter;
  std::size_t max_line_length;
  std::string truncation_message;
};

class ThreadNameLoggingFlag : public spdlog::custom_flag_formatter {
public:
  void format(const spdlog::details::log_msg&, const std::tm&,
              spdlog::memory_buf_t& dest) override {
    // Get the thread name, padded to 15 characters, as that is the maximum allowed thread name
    // size, and the padding aligns the logs to make them more readable.
    static thread_local std::string thread_name = []() {
      std::string name = GetCurrentThreadName();
      name.resize(15, ' ');
      return name;
    }();
    dest.append(thread_name.data(), thread_name.data() + thread_name.size());
  }

  std::unique_ptr<custom_flag_formatter> clone() const override {
    return spdlog::details::make_unique<ThreadNameLoggingFlag>();
  }
};

std::unique_ptr<spdlog::formatter> CreateLogFormatter(std::size_t max_line_length) {
  // Setup a formatter to include the thread name.
  auto formatter = std::make_unique<spdlog::pattern_formatter>();
  formatter->add_flag<ThreadNameLoggingFlag>('*').set_pattern(
      "[%Y-%m-%d %H:%M:%S.%e] [%*] [%l] %v");

  // Wrap it with another formatter which truncates long lines.
  return std::make_unique<SpdlogTruncatingFormatter>(std::move(formatter), max_line_length);
}

LoggingInitialiser::LoggingInitialiser() {
  spdlog::set_formatter(CreateLogFormatter(kDefaultMaxLineLength));
  spdlog::flush_on(spdlog::level::info);
  spdlog::default_logger()->flush_on(spdlog::level::info);

  // By default, we use the info log level in release mode, or if the SOMNIA_DEFAULT_TO_INFO_LOG
  // environment variable is set (which we set in tests), or if we are in CI (in order to make the
  // CI logs less spammy).
  if (!kDebugMode || EnvironmentVariableIsDefined("SOMNIA_DEFAULT_TO_INFO_LOG") ||
      EnvironmentVariableIsDefined("BUILD_CI")) {
    spdlog::set_level(spdlog::level::info);
  } else {
    spdlog::set_level(spdlog::level::debug);
  }
}

void LoggingInitialiser::OverrideFormatter(std::size_t max_line_length) {
  spdlog::set_formatter(CreateLogFormatter(max_line_length));
}

void WatchForFileUpdates(const std::string& file_path, std::function<bool()> on_callback) {
  // Create an inotify instance in blocking mode.
  int inotify_fd = inotify_init1(0);
  RELEASE_ASSERT(inotify_fd >= 0);

  // Add the file to be monitored.
  int watch_descriptor = inotify_add_watch(inotify_fd, file_path.c_str(), IN_MODIFY);
  RELEASE_ASSERT(watch_descriptor >= 0);

  // Setup the polling for events.
  struct pollfd pfd;
  pfd.fd = inotify_fd;
  pfd.events = POLLIN;

  // Then poll for modification events.
  const size_t buffer_size = 1024 * (sizeof(inotify_event) + 16);
  char buffer[buffer_size];
  while (true) {
    // Wait for an event or timeout at 100ms.
    int poll_result = poll(&pfd, 1, 100);
    if (poll_result < 0 && errno == EINTR) {
      // The poll was interrupted due to a signal, restart it.
      continue;
    }
    RELEASE_ASSERT(poll_result >= 0);

    if (poll_result == 0) {
      // We timed out waiting for the modification. See if the caller wishes to carry on.
      if (!on_callback()) {
        break;
      }
    }

    if (pfd.revents & POLLIN) {
      // Read inotify events
      int length = read(inotify_fd, buffer, buffer_size);
      RELEASE_ASSERT(length >= 0);

      // Process all events in the buffer
      int i = 0;
      while (i < length) {
        inotify_event* event = (inotify_event*)&buffer[i];
        if (event->mask & IN_MODIFY) {
          // The file was modified.
          on_callback();
        }
        i += sizeof(inotify_event) + event->len;
      }
    }
  }

  // Cleanup the inotify.
  inotify_rm_watch(inotify_fd, watch_descriptor);
  close(inotify_fd);
}

// When we duplicate logs to a file, we also start a child process which forwards writes to the file
// to STDOUT, for convenience. This function starts that child process, and returns its PID.
int StartLoggingChildProcess(int original_stdout_fd, std::string filename) {
  int child_pid = fork();
  if (child_pid == 0) {
    auto handle_quit = [](int) {
      // We currently ignore SIGTERM/SIGINT signals, as this process will quit by itself if when the
      // main process quits. This is to avoid the logging process dying before the main process (in
      // the case where both are SIGTERM'd at the same time).
    };
    AddTerminateHandler(handle_quit);
    AddInterruptHandler(handle_quit);

    // We are now in the child process. Change the process name.
    SetProcessName("somnia_logging");

    // The parent process sends us a SIGUSR1 signal whenever it rotates the log, in which case we
    // drain our current file and start reading from the next one.
    static std::atomic<std::uint64_t> log_rotation_index = 0;
    auto result = signal(SIGUSR1, [](int signo) {
      if (signo == SIGUSR1) {
        // The parent has told us they have rotated the log. Notify the loop below that this is the
        // case.
        log_rotation_index++;
      }
    });
    RELEASE_ASSERT(result != SIG_ERR);

    // And read the log file until the parent process stops. The parent process can rotate the log
    // file, which we pick up in the SIGUSR1 handler above. If this happens, we drain the old log
    // file and start reading from the new one.
    while (true) {
      // Remember the rotation index when we started reading this file.
      std::uint64_t this_file_rotation_index = log_rotation_index;

      // Open the current log file.
      int log_read_fd = open(filename.c_str(), O_RDONLY);

      // And watch for all updates to it.
      WatchForFileUpdates(filename, [&] {
        // Load the current log rotation index before we drain the file.
        std::uint64_t current_rotation_index = log_rotation_index;

        // Then read the file until we hit EOF.
        char buffer[1024];
        while (true) {
          // Read data from the file.
          ssize_t bytes_read = read(log_read_fd, buffer, sizeof(buffer));
          if (bytes_read == 0) {
            break;
          } else if (bytes_read < 0) {
            perror("Error reading from file");
            break;
          }

          // Write the data to STDOUT.
          ssize_t bytes_written = 0;
          while (bytes_written < bytes_read) {
            ssize_t write_result =
                write(original_stdout_fd, buffer + bytes_written, bytes_read - bytes_written);
            if (write_result < 0) {
              perror("Error writing to STDOUT");
              break;
            }
            bytes_written += write_result;
          }
        }

        // Then check to see if the parent process had rotated the log file before we drained it.
        if (this_file_rotation_index != current_rotation_index) {
          // The parent has rotated the log file. Return false to stop watching this file (now it is
          // drained) and re-load the file at the log path (which is the new file).
          return false;
        }

        // Then return true iff the parent process is still alive.
        return kill(getppid(), 0) == 0;
      });

      if (kill(getppid(), 0) != 0) {
        // The parent has closed, so stop the loop.
        break;
      }
    }

    // Then exit gracefully.
    std::exit(0);
  }

  return child_pid;
}

// In Linux there is not a convenient way to duplicate output that would normally go to stdout and
// stderr into both a file and the terminal.
//
// To achieve this, we redirect stdout and stderr into the file, and then spawn a child process that
// reads all updates from that log file into the terminal. This means that writes to stdout
// _definitely_ make their way into the file, but there is a race condition with the data appearing
// in the terminal in the case of unclean exists (although this almost always makes it to the
// terminal).
void DuplicateOutputToFile(std::string filename, std::uint64_t max_file_size) {
  // We can only setup one log file per process.
  static bool has_been_setup = false;
  RELEASE_ASSERT(!has_been_setup);
  has_been_setup = true;

  // Open the log file to write.
  int log_write_fd = open(filename.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (log_write_fd < 0) {
    spdlog::fatal("Failed to open log file at {}: {}", filename, strerror(errno));
  }

  // Disable buffering for stdout and stderr.
  setbuf(stdout, NULL);
  setbuf(stderr, NULL);

  // Copy stdout so that we can read updates to our log file.
  int original_stdout_fd = dup(STDOUT_FILENO);
  RELEASE_ASSERT(original_stdout_fd >= 0);

  // Duplicate stdout to the file.
  int result = dup2(log_write_fd, STDOUT_FILENO);
  RELEASE_ASSERT(result >= 0);

  // Duplicate stderr to the file.
  result = dup2(log_write_fd, STDERR_FILENO);
  RELEASE_ASSERT(result >= 0);

  // Then close the log file descriptor, as it is no longer required.
  close(log_write_fd);

  // Then start a child process to forward all writes to the log file to stdout.
  int child_pid = StartLoggingChildProcess(original_stdout_fd, filename);

  // Then start a background task which will rotate the log if it gets too large.
  static BackgroundInterval rotate_log_task{
      "log_rot", std::chrono::seconds(5), [child_pid, filename, max_file_size] {
        if (FileSize(filename) < max_file_size) {
          // The log file does not need to be rotated yet.
          return;
        }

        // The log file is too large, and we need to rotate it without missing any logs in the files
        // or the STDOUT forwarder.
        //
        // Rename the current log file to a rotated filename. Writes will still go to the file
        // regardless of the rename, and `WatchForFileUpdates` will continue following this file.
        std::time_t current_time = std::time(nullptr);
        std::string old_file_name =
            fmt::format("{}.{:%Y-%m-%dT%H-%M-%S}", filename, fmt::localtime(current_time));
        int result = rename(filename.c_str(), old_file_name.c_str());
        if (result != 0) {
          spdlog::fatal("Failed to rename rotated log file at {}: {}", filename, strerror(errno));
        }

        // Then create a new file at the log path.
        int new_log_fd = open(filename.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (new_log_fd < 0) {
          spdlog::fatal("Failed to open log file at {}: {}", filename, strerror(errno));
        }

        // Then route STDOUT and STDERR to this new file descriptor.
        result = dup2(new_log_fd, STDOUT_FILENO);
        RELEASE_ASSERT(result >= 0);

        // Duplicate stderr to the file.
        result = dup2(new_log_fd, STDERR_FILENO);
        RELEASE_ASSERT(result >= 0);

        // Then send SIGUSR1 to the child process, to tell it to drain the old file and pick up the
        // new one.
        result = kill(child_pid, SIGUSR1);
        RELEASE_ASSERT(result >= 0);

        spdlog::info("Rotated log file into {}. Logs continuing in {}", old_file_name, filename);
      }};
}

void DisableLogging() {
  // We disable logging by setting the level to off.
  spdlog::default_logger()->set_level(spdlog::level::off);
}

void DisableLogFormatting() {
  // Set the pattern to only the text.
  spdlog::set_pattern("%v");
}

void OnlyLogToStderr() {
  auto& sinks = spdlog::default_logger()->sinks();
  // Delete any existing sinks
  sinks.clear();
  // Add a stderr sink
  auto stderr_sink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
  sinks.push_back(stderr_sink);
}

}  // namespace somnia