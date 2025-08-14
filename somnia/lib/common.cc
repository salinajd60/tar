#include "somnia/lib/common.h"

#include "metrics.h"
#include "somnia/lib/mmap_buffer.h"
#include "tcmalloc/malloc_extension.h"
#include <backward.hpp>
#include <execinfo.h>
#include <linux/mman.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>

#include <expected>
#include <mutex>

#ifdef SOMNIA_ANTITHESIS
#include "antithesis_instrumentation.h"
#endif

namespace somnia {

void LogAssertFailure(const char* macro_invocation, const char* function, const char* file,
                      std::size_t line, const char* message) {
  if (message != nullptr && strcmp(message, "") != 0) {
    spdlog::critical("{} failed in {} ({}:{}): {}", macro_invocation, function, file, line,
                     message);
  } else {
    spdlog::critical("{} failed in {} ({}:{})", macro_invocation, function, file, line);
  }
}

bool PathExists(const std::string& path) {
  std::error_code ec;
  bool result = std::filesystem::exists(path, ec);
  if (ec) {
    spdlog::error("Failed to check if {} exists, returning false: {}", path, ec.message());
  }
  return result;
}

void CopyFile(const std::string& from, const std::string& to) {
  std::error_code ec;
  bool result = std::filesystem::copy_file(from, to, std::filesystem::copy_options::none, ec);
  if (!result) {
    spdlog::fatal("Failed to copy file {} to {}: {}", from, to, ec.message());
  }
}

void MoveFile(const std::string& from, const std::string& to) {
  try {
    // First try and move the file with a standard rename operation. This does not support moving
    // across partitions, in which case an filesystem_error is thrown.
    std::filesystem::rename(from, to);
  } catch (const std::filesystem::filesystem_error& e) {
    // The rename failed, likely due to from and to being on different partitions. Try copying the
    // file and then deleting the source instead.
    CopyFile(from, to);

    // Delete the source file.
    DeleteFileOrDirectory(from);
  }
}

void DeleteFileOrDirectory(const std::string& file_name) {
  std::error_code ec;
  std::size_t num_files_removed = std::filesystem::remove_all(file_name, ec);
  if (ec || num_files_removed == 0) {
    spdlog::fatal("Failed to delete file or directory {}: {}", file_name, ec.message());
  }
}

bool IsDirectory(const std::string& path) {
  std::error_code ec;
  bool result = std::filesystem::is_directory(path, ec);
  if (ec) {
    spdlog::fatal("Failed to check if {} is a regular file: {}", path, ec.message());
  }
  return result;
}

void CreateDirectoryIfNotExists(const std::string& path) {
  if (PathExists(path)) {
    if (IsDirectory(path)) {
      // The directory already exists.
      return;
    } else {
      spdlog::fatal("Attempt to create directory at {} but it is already a file.", path);
      return;
    }
  }

  std::error_code ec;
  std::filesystem::create_directories(path, ec);
  if (ec) {
    spdlog::fatal("Failed to create directory \"{}\": {}", path, ec.message());
  }
}

std::string ToLowerCase(std::string string) {
  std::transform(string.begin(), string.end(), string.begin(),
                 [](unsigned char c) { return std::tolower(c); });
  return string;
}

void WriteBinaryFile(const std::string& file_name, Span<const std::uint8_t> data) {
  std::ofstream fout(file_name, std::ios::out | std::ios::binary);
  fout.write(reinterpret_cast<const char*>(data.data()), data.size());
  RELEASE_ASSERT(fout.is_open());
  fout.close();
}

void WriteStringFile(const std::string& file_name, const std::string& data) {
  std::ofstream fout(file_name, std::ios::out | std::ios::binary);
  RELEASE_ASSERT(fout.is_open());
  fout.write(data.data(), data.size());
  fout.close();
}

void ReadBinaryFile(const std::string& file_name, std::vector<std::uint8_t>& output) {
  if (!std::filesystem::exists(file_name)) {
    spdlog::fatal("The file {} does not exist.", file_name);
  }

  std::ifstream file(file_name, std::ios::in | std::ios::binary);
  file.unsetf(std::ios::skipws);

  // Get the file size.
  std::streampos file_size;
  file.seekg(0, std::ios::end);
  file_size = file.tellg();
  file.seekg(0, std::ios::beg);

  output.resize(file_size);
  file.read(reinterpret_cast<char*>(output.data()), output.size());
  RELEASE_ASSERT(file.is_open());
  file.close();
}

std::vector<std::uint8_t> ReadBinaryFile(const std::string& file_name) {
  std::vector<std::uint8_t> result;
  ReadBinaryFile(file_name, result);
  return result;
}

std::string ReadStringFile(const std::string& file_name) {
  std::vector<std::uint8_t> data;
  ReadBinaryFile(file_name, data);
  return std::string{reinterpret_cast<const char*>(data.data()), data.size()};
}

std::size_t FileSize(const std::string& file_name) {
  std::ifstream file(file_name, std::ifstream::ate | std::ifstream::binary);
  RELEASE_ASSERT(file);
  return file.tellg();
}

bool StringEndsWith(const std::string_view& full_string, const std::string_view& ending) {
  if (full_string.length() >= ending.length()) {
    return (0 ==
            full_string.compare(full_string.length() - ending.length(), ending.length(), ending));
  } else {
    return false;
  }
}

bool StringContains(const std::string_view& full_string, const std::string_view& substring) {
  return full_string.find(substring) != std::string::npos;
}

std::vector<std::string> SplitString(const std::string& s, char delimiter) {
  std::vector<std::string> result;
  std::stringstream ss(s);
  std::string item;
  while (getline(ss, item, delimiter)) {
    result.push_back(item);
  }
  return result;
}

std::string JoinString(const std::vector<std::string>& strings, const std::string_view& delimeter) {
  std::ostringstream ss;
  for (int i = 0; i < strings.size(); i++) {
    ss << strings[i];
    if (i != strings.size() - 1) {
      ss << delimeter;
    }
  }
  return ss.str();
}

std::string_view TrimString(const std::string_view& string) {
  const auto string_begin = string.find_first_not_of(" \t\n");
  if (string_begin == std::string::npos) {
    return "";
  }

  const auto string_end = string.find_last_not_of(" \t\n");
  const auto string_range = string_end - string_begin + 1;
  return string.substr(string_begin, string_range);
}

std::string ReplaceSubstring(std::string string, const std::string_view& substring,
                             const std::string_view& replacement) {
  std::size_t start_pos = 0;
  while ((start_pos = string.find(substring, start_pos)) != std::string::npos) {
    string.replace(start_pos, substring.length(), replacement);
    start_pos += replacement.length();
  }
  return string;
}

void GenerateRandomBytes(Span<std::uint8_t> data) {
  if (!RAND_bytes(data.data(), data.size())) {
    RELEASE_ASSERT(false && "Cannot generate random bytes");
  }
}

void GenerateNonRandomBytes(std::mt19937& generator, Span<std::uint8_t> data) {
  std::uniform_int_distribution<> dist(0, 255);
  for (std::size_t i = 0; i < data.size(); i++) {
    data[i] = dist(generator);
  }
}

void GenerateNonRandomBytes(std::uint64_t seed, Span<std::uint8_t> data) {
  std::mt19937 rng(seed);
  GenerateNonRandomBytes(rng, data);
}

void PrintStacktrace(void) {
  backward::StackTrace st;
  st.load_here(32);
  backward::Printer p;
  p.object = true;
  p.color_mode = backward::ColorMode::always;
  p.address = true;
  p.print(st, stderr);
}

void SetThreadName(std::thread& thread, const std::string& name) {
  pthread_setname_np(thread.native_handle(), name.c_str());
}

std::array<std::uint8_t, 20> Sha1Hash(ByteSpanConst data) {
  std::array<std::uint8_t, 20> hash;
  SHA1(data.data(), data.size(), hash.data());
  return hash;
}

void ParseURL(const std::string& url, std::string& protocol, std::string& hostname,
              std::uint16_t& port, std::string& path) {
  // Find protocol if present
  size_t protocol_end = url.find("://");
  size_t start_pos;

  if (protocol_end != std::string::npos) {
    protocol = url.substr(0, protocol_end);
    start_pos = protocol_end + 3;
  } else {
    // Default to http if the protocol is missing.
    protocol = "http";
    start_pos = 0;
  }

  // Find the end of the hostname (marked by '/' or ':')
  size_t end_pos = url.find('/', start_pos);
  if (end_pos != std::string::npos) {
    // Set the path of the URL.
    path = url.substr(end_pos);
  } else {
    // Set the default path.
    path = "/";
    end_pos = url.length();
  }

  // Check for port
  size_t colon_pos = url.find(':', start_pos);
  if (colon_pos != std::string::npos && colon_pos < end_pos) {
    hostname = url.substr(start_pos, colon_pos - start_pos);
    port = std::stoi(url.substr(colon_pos + 1, end_pos - colon_pos - 1));
  } else {
    hostname = url.substr(start_pos, end_pos - start_pos);

    // Set default ports based on protocol
    if (protocol == "https") {
      port = 443;
    } else {
      port = 80;
    }
  }
}

std::string EscapeBinaryString(const std::string& input) {
  // We consider the printable ASCII characters from >= 32 to <= 126. Note that this includes SPACE.
  std::ostringstream output;
  output << std::hex << std::setfill('0');
  for (char c : input) {
    if (std::isprint(c)) {
      // This is a printable character.
      output << static_cast<char>(c);
    } else {
      // This is a non-printable character. Escape it in the string.
      output << "\\x" << std::setw(2) << static_cast<int>(c);
    }
  }
  return output.str();
}

bool IsInCI() {
  return EnvironmentVariableIsDefined("BUILD_CI");
}

std::string CreateTemporaryFile() {
  // Create a temporary file which is deleted when the program is terminated.
  char filename_template[] = "/tmp/somnia.XXXXXX";
  int file_descriptor = mkstemp(filename_template);
  RELEASE_ASSERT(file_descriptor >= 0);
  RELEASE_ASSERT(close(file_descriptor) == 0);
  return filename_template;
}

std::string CreateTemporaryDirectory() {
  // Create a temporary directory which is deleted when the program is terminated.
  char filename_template[] = "/tmp/somnia.XXXXXX";
  char* path = mkdtemp(filename_template);
  RELEASE_ASSERT(path != nullptr);
  return path;
}

std::string GetCurrentThreadName() {
  char buffer[16];
  pthread_getname_np(pthread_self(), buffer, 16);
  return std::string{buffer};
}

std::string GetThreadName(std::thread& thread) {
  pthread_t handle = thread.native_handle();
  char buffer[16];
  pthread_getname_np(handle, buffer, 16);
  return std::string{buffer};
}

void SetProcessName(const std::string& name) {
  prctl(PR_SET_NAME, reinterpret_cast<unsigned long>(name.c_str()));
}

bool EnvironmentVariableIsDefined(const char* variable_name) {
  return std::getenv(variable_name) != nullptr;
}

std::pair<bool, std::string> RunShellCommand(const std::string& command) {
  std::array<char, 128> buffer;
  std::string result;
  FILE* pipe = popen(command.c_str(), "r");
  if (!pipe) {
    spdlog::error("Failed to run command {}", command);
    pclose(pipe);
    RELEASE_ASSERT(false);
  }

  // Read the output.
  while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
    result += buffer.data();
  }

  // Then close it, getting the exit code.
  int exit_code = WEXITSTATUS(pclose(pipe));
  return {exit_code == 0, result};
}

std::default_random_engine& RandomGenerator() {
  static thread_local std::default_random_engine engine(std::random_device{}());
  return engine;
}

bool PinThreadToCores(const std::vector<std::size_t>& cores) {
  cpu_set_t cpuset;
  CPU_ZERO(&cpuset);
  for (std::size_t core : cores) {
    CPU_SET(core, &cpuset);
  }
  int result = pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
  bool success = result == 0;

  if (!success) {
    spdlog::warn("Failed to pin thread to core with error {}: {}", errno, strerror(errno));
  }
  return success;
}

void AddInterruptHandler(void (*handler)(int)) {
  struct sigaction interrupt_handler;

  interrupt_handler.sa_handler = handler;
  sigemptyset(&interrupt_handler.sa_mask);
  interrupt_handler.sa_flags = 0;
  sigaction(SIGINT, &interrupt_handler, NULL);
}

void AddTerminateHandler(void (*handler)(int)) {
  struct sigaction interrupt_handler;

  interrupt_handler.sa_handler = handler;
  sigemptyset(&interrupt_handler.sa_mask);
  interrupt_handler.sa_flags = 0;
  sigaction(SIGTERM, &interrupt_handler, NULL);
}

void DisableSIGPIPE() {
  static bool has_been_disabled = false;

  // This can be called from multiple threads.
  static std::mutex lock;
  std::lock_guard guard(lock);
  if (!has_been_disabled) {
    // Disable the SIGPIPE signal.
    spdlog::debug("Disabling SIGPIPE.");
    signal(SIGPIPE, SIG_IGN);
    has_been_disabled = true;
  }
}

void ParallelForEachInNewProcesses(std::size_t num_processes,
                                   std::function<void(std::size_t)> func) {
  // We fork this process `num_processes` times, and collect the child PIDs so we can wait at the
  // end in the parent process.
  std::vector<pid_t> child_pids;
  for (std::size_t i = 0; i < num_processes; ++i) {
    pid_t child_pid = fork();
    RELEASE_ASSERT(child_pid >= 0);

    if (child_pid == 0) {
      // This is the child process. Run the callback.
      func(i);

      // And quick exit the child process.
      std::quick_exit(0);
    } else {
      // This is the parent process. Add the child PID so we can wait at the end.
      child_pids.push_back(child_pid);
    }
  }

  // Poll the exit codes of all children. If any returned the failure exit code, crash the parent
  // (and all children).
  while (true) {
    bool all_children_finished = true;
    for (std::int64_t i = 0; i < child_pids.size(); i++) {
      pid_t child_pid = child_pids[i];
      int status;
      pid_t result = waitpid(child_pid, &status, WNOHANG);
      RELEASE_ASSERT(result >= 0);

      if (result == 0) {
        // This child is still running.
        all_children_finished = false;
        continue;
      }

      // This child has exited. See if it returned zero.
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        // One of the children failed. Kill all still-running children.
        for (pid_t other_child : child_pids) {
          kill(other_child, SIGKILL);
        }

        // And wait for them to stop.
        for (pid_t other_child : child_pids) {
          waitpid(other_child, nullptr, 0);
        }

        // Then exit the parent.
        spdlog::fatal("Child of ParallelForEachInNewProcesses failed with exit code {}",
                      WIFEXITED(status) ? WEXITSTATUS(status) : 128);
      } else {
        // The child exited normally. Remove it from the list of children.
        child_pids.erase(child_pids.begin() + i);
        i--;
      }
    }

    if (all_children_finished) {
      // All child processes ended normally.
      break;
    }

    // Wait before we check again.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

DynamicStackRawThread::DynamicStackRawThread(std::uint64_t stack_size_bytes,
                                             std::function<void()> in_func)
: func{std::move(in_func)} {
  // Create the thread attributes.
  pthread_attr_t attr;
  int result = pthread_attr_init(&attr);
  RELEASE_ASSERT(result == 0);

  // Set the stack size.
  result = pthread_attr_setstacksize(&attr, stack_size_bytes);
  RELEASE_ASSERT(result == 0);

  // Call pthread_create.
  result = pthread_create(
      &thread, &attr,
      [](void* self_ptr) -> void* {
        static_cast<DynamicStackRawThread*>(self_ptr)->func();
        return nullptr;
      },
      this);
  RELEASE_ASSERT(result == 0);

  // Clean up the attributes.
  pthread_attr_destroy(&attr);
}

DynamicStackRawThread::~DynamicStackRawThread() {
  Join();
}

void DynamicStackRawThread::SetThreadName(const std::string& name) {
  pthread_setname_np(thread, name.c_str());
}

void DynamicStackRawThread::Join() {
  std::lock_guard guard{join_lock};
  if (has_joined) {
    return;
  }

  int result = pthread_join(thread, nullptr);
  RELEASE_ASSERT(result == 0);
  has_joined = true;
}

bool DynamicStackRawThread::CurrentThreadIsMainThread() {
  return getpid() == gettid();
}

std::size_t DynamicStackRawThread::GetCurrentThreadStackSize() {
  // Get current thread attributes.
  pthread_attr_t attr;
  int result = pthread_getattr_np(pthread_self(), &attr);
  RELEASE_ASSERT(result == 0);

  // Get the stack size from the attributes.
  std::size_t stack_size;
  result = pthread_attr_getstacksize(&attr, &stack_size);
  RELEASE_ASSERT(result == 0);

  // Clean up the attributes.
  pthread_attr_destroy(&attr);
  return stack_size;
}

// This is adapted from `backward::SignalHandling`, but allows live disabling of the backtrace.
class SignalHandler {
public:
  static std::atomic_bool kGloballyEnabled;

  static std::vector<int> make_default_signals() {
    const int posix_signals[] = {
        // Signals for which the default action is "Core".
        SIGABRT,  // Abort signal from abort(3)
        SIGBUS,   // Bus error (bad memory access)
        SIGFPE,   // Floating point exception
        SIGILL,   // Illegal Instruction
        SIGIOT,   // IOT trap. A synonym for SIGABRT
        SIGQUIT,  // Quit from keyboard
        SIGSEGV,  // Invalid memory reference
        SIGSYS,   // Bad argument to routine (SVr4)
        SIGTRAP,  // Trace/breakpoint trap
        SIGXCPU,  // CPU time limit exceeded (4.2BSD)
        SIGXFSZ,  // File size limit exceeded (4.2BSD)
    };
    return std::vector<int>(posix_signals,
                            posix_signals + sizeof posix_signals / sizeof posix_signals[0]);
  }

  SignalHandler(const std::vector<int>& posix_signals = make_default_signals()) : _loaded(false) {
    bool success = true;

    const size_t stack_size = 1024 * 1024 * 8;
    _stack_content.reset(static_cast<char*>(malloc(stack_size)));
    if (_stack_content) {
      stack_t ss;
      ss.ss_sp = _stack_content.get();
      ss.ss_size = stack_size;
      ss.ss_flags = 0;
      if (sigaltstack(&ss, nullptr) < 0) {
        success = false;
      }
    } else {
      success = false;
    }

    for (size_t i = 0; i < posix_signals.size(); ++i) {
      struct sigaction action;
      memset(&action, 0, sizeof action);
      action.sa_flags = static_cast<int>(SA_SIGINFO | SA_ONSTACK | SA_NODEFER | SA_RESETHAND);
      sigfillset(&action.sa_mask);
      sigdelset(&action.sa_mask, posix_signals[i]);
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdisabled-macro-expansion"
#endif
      action.sa_sigaction = &sig_handler;
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

      int r = sigaction(posix_signals[i], &action, nullptr);
      if (r < 0) {
        success = false;
      }
    }

    _loaded = success;
  }

  bool loaded() const {
    return _loaded;
  }

  static void handleSignal(int signal, siginfo_t* info, void* _ctx) {
    if (!kGloballyEnabled) {
      // The signal handler has been disabled.
      return;
    }

    // Disable spdlog logging now that we have hit a signal, so other threads do not interleave with
    // the stack trace.
    DisableLogging();

    ucontext_t* uctx = static_cast<ucontext_t*>(_ctx);

    backward::StackTrace st;
    void* error_addr = nullptr;
#ifdef REG_RIP  // x86_64
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext.gregs[REG_RIP]);
#elif defined(REG_EIP)  // x86_32
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext.gregs[REG_EIP]);
#elif defined(__arm__)
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext.arm_pc);
#elif defined(__aarch64__)
#if defined(__APPLE__)
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__pc);
#else
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext.pc);
#endif
#elif defined(__mips__)
    error_addr =
        reinterpret_cast<void*>(reinterpret_cast<struct sigcontext*>(&uctx->uc_mcontext)->sc_pc);
#elif defined(__ppc__) || defined(__powerpc) || defined(__powerpc__) || defined(__POWERPC__)
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext.regs->nip);
#elif defined(__riscv)
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext.__gregs[REG_PC]);
#elif defined(__s390x__)
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext.psw.addr);
#elif defined(__APPLE__) && defined(__x86_64__)
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__rip);
#elif defined(__APPLE__)
    error_addr = reinterpret_cast<void*>(uctx->uc_mcontext->__ss.__eip);
#else
#warning ":/ sorry, ain't know no nothing none not of your architecture!"
#endif
    if (error_addr) {
      st.load_from(error_addr, 32, reinterpret_cast<void*>(uctx), info->si_addr);
    } else {
      st.load_here(32, reinterpret_cast<void*>(uctx), info->si_addr);
    }

    backward::Printer printer;
    printer.address = true;
    printer.print(st, stderr);
#if _XOPEN_SOURCE >= 700 || _POSIX_C_SOURCE >= 200809L
    psiginfo(info, nullptr);
#else
    (void)info;
#endif
  }

private:
  backward::details::handle<char*> _stack_content;
  bool _loaded;

#ifdef __GNUC__
  __attribute__((noreturn))
#endif
  static void
  sig_handler(int signo, siginfo_t* info, void* _ctx) {
    handleSignal(signo, info, _ctx);

    // try to forward the signal.
    raise(info->si_signo);

    // terminate the process immediately.
    puts("watf? exit");
    _exit(EXIT_FAILURE);
  }
};

#ifdef SOMNIA_ANTITHESIS
// In antithesis we disable the signal handler by default, as antithesis has its own signal handler
// to generate core dumps.
std::atomic_bool SignalHandler::kGloballyEnabled = false;
#else
std::atomic_bool SignalHandler::kGloballyEnabled = true;
#endif

// Print a stack trace on any abort.
SignalHandler sh;

void SetBacktraceEnabled(bool enabled) {
  SignalHandler::kGloballyEnabled = enabled;
}

struct TCMallocMetricSampler {
  TCMallocMetricSampler()
  : background_interval{"tcmalloc_metric", std::chrono::seconds(10), [this] { UpdateMetrics(); }} {}

  NON_COPYABLE_OR_MOVABLE(TCMallocMetricSampler);

private:
  UnorderedMap<std::string, std::unique_ptr<GaugeMetric<std::uint64_t>>> bytes_per_thread_metrics;
  BackgroundInterval background_interval;

  void UpdateMetrics() {
    // Take a snapshot.
    auto profile = tcmalloc::MallocExtension::SnapshotCurrent(tcmalloc::ProfileType::kHeap);

    // Then go through each sample, counting the allocations in each thread.
    UnorderedMap<std::string, std::uint64_t> counts_per_thread;
    profile.Iterate([&](const tcmalloc::Profile::Sample& sample) {
      // Copy the thread name into a string.
      std::string thread_name{sample.thread_name};

      // And count this thread.
      counts_per_thread[thread_name] += sample.sum;
    });

    // Then update the metrics for each thread.
    for (const auto& [thread_name, total_bytes] : counts_per_thread) {
      if (!bytes_per_thread_metrics.count(thread_name)) {
        bytes_per_thread_metrics.emplace(
            thread_name,
            std::make_unique<GaugeMetric<std::uint64_t>>("tcmalloc_allocation_samples_per_thread",
                                                         MetricLabels{{"thread", thread_name}}));
      }
      bytes_per_thread_metrics.at(thread_name)->Set(total_bytes);
    }
  }
};

// Run a metrics sampler.
TCMallocMetricSampler kMetricsSampler;

}  // namespace somnia