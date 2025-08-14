#pragma once

#include "absl/base/internal/endian.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "blake.h"
#include "somnia/lib/antithesis/antithesis.h"
#include "somnia/lib/build_version.h"
#include "somnia/lib/collections.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/dynamic_slab.h"
#include "somnia/lib/logging.h"
#include "somnia/lib/optional.h"
#include "somnia/lib/result.h"
#include "somnia/lib/tagged_variant.h"
#include "somnia/lib/traits.h"
#include "somnia/lib/variant_match.h"
#include <concurrentqueue.h>
#include <readerwritercircularbuffer.h>
#include <readerwriterqueue.h>
#include <barrier>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace somnia {

#define IMPLEMENT_TRIVIAL_EQUALITY(Type)                                  \
  inline bool operator==(const Type& a, const Type& b) {                  \
    static_assert(somnia::traits::IsDefinitelyTriviallyComparable<Type>); \
    return std::memcmp(&a, &b, sizeof(Type)) == 0;                        \
  }                                                                       \
  inline bool operator!=(const Type& a, const Type& b) {                  \
    static_assert(somnia::traits::IsDefinitelyTriviallyComparable<Type>); \
    return std::memcmp(&a, &b, sizeof(Type)) != 0;                        \
  };

#define LOG_NO_ALLOC(str, ...)                                \
  {                                                           \
    char buffer[2048];                                        \
    snprintf(buffer, 2048, str, ##__VA_ARGS__);               \
    int value = write(STDOUT_FILENO, buffer, strlen(buffer)); \
    (void)value;                                              \
    fflush(stdout);                                           \
  }

#define LOG_STDERR_NO_ALLOC(str, ...)                         \
  {                                                           \
    char buffer[2048];                                        \
    snprintf(buffer, 2048, str, ##__VA_ARGS__);               \
    int value = write(STDERR_FILENO, buffer, strlen(buffer)); \
    (void)value;                                              \
  }

#define RELEASE_ASSERT_NO_ALLOC(x)                                                           \
  do {                                                                                       \
    if (UNLIKELY(!(x))) {                                                                    \
      SetBacktraceEnabled(false);                                                            \
      LOG_STDERR_NO_ALLOC("RELEASE_ASSERT failed: %s in file %s line %d.\n", (#x), __FILE__, \
                          __LINE__);                                                         \
      abort();                                                                               \
    }                                                                                        \
  } while (0)

// This defines a static const ByteSpanConst of a file embedded with the `embed_binary` build
// target.
#define SOMNIA_DEFINE_EMBEDDED_BINARY_FILE(symbol_name, span_name) \
  extern "C" {                                                     \
  extern const std::uint8_t _binary_##symbol_name##_start;         \
  extern const std::uint8_t _binary_##symbol_name##_end;           \
  }                                                                \
  static const somnia::ByteSpanConst span_name = {                 \
      &_binary_##symbol_name##_start,                              \
      static_cast<std::size_t>(&_binary_##symbol_name##_end - &_binary_##symbol_name##_start)};

// This gas price avoids overflow when being multiplied with a 64-bit gas value. In practice our gas
// is limited to 48 bits.
static constexpr uint256 kMaxPossibleGasPrice = (uint256{1} << (256 - 64)) - 1;

bool PathExists(const std::string& path);
void CopyFile(const std::string& from, const std::string& to);
void DeleteFileOrDirectory(const std::string& file_name);
bool IsDirectory(const std::string& path);
void CreateDirectoryIfNotExists(const std::string& file_name);
std::string ToLowerCase(std::string string);
void WriteBinaryFile(const std::string& file_name, Span<const std::uint8_t> data);
void WriteStringFile(const std::string& file_name, const std::string& data);
void ReadBinaryFile(const std::string& file_name, std::vector<std::uint8_t>& output);
std::vector<std::uint8_t> ReadBinaryFile(const std::string& file_name);
std::string ReadStringFile(const std::string& file_name);
std::size_t FileSize(const std::string& file_name);
void MoveFile(const std::string& from, const std::string& to);
bool StringEndsWith(const std::string_view& full_string, const std::string_view& ending);
bool StringContains(const std::string_view& full_string, const std::string_view& substring);
std::vector<std::string> SplitString(const std::string& s, char delimiter);
std::string JoinString(const std::vector<std::string>&, const std::string_view& delimeter);
std::string_view TrimString(const std::string_view& string);
std::string ReplaceSubstring(std::string string, const std::string_view& substring,
                             const std::string_view& replacement);
void GenerateRandomBytes(Span<std::uint8_t> data);
void GenerateNonRandomBytes(std::mt19937& generator, Span<std::uint8_t> data);
void GenerateNonRandomBytes(std::uint64_t seed, Span<std::uint8_t> data);
void PrintStacktrace();
void SetThreadName(std::thread& thread, const std::string& name);
std::array<std::uint8_t, 20> Sha1Hash(ByteSpanConst data);
std::string CreateTemporaryFile();
std::string CreateTemporaryDirectory();
std::string GetCurrentThreadName();
std::string GetThreadName(std::thread& thread);
void SetProcessName(const std::string& name);
void SetBacktraceEnabled(bool enabled);
// This method is guaranteed not to allocate.
bool EnvironmentVariableIsDefined(const char* variable_name);
std::pair<bool, std::string> RunShellCommand(const std::string& command);
void ParseURL(const std::string& url, std::string& protocol, std::string& hostname,
              std::uint16_t& port, std::string& path);
// This returns a string with all non-printable ASCII characters escaped.
std::string EscapeBinaryString(const std::string& input);

ALLOW_OVERFLOW FORCE_INLINE std::uint64_t KeepLeastSignificantBit(std::uint64_t cell_value) {
  return cell_value & -cell_value;
}

// Returns the number of trailing zeros in binary format for a non-zero uint64.
FORCE_INLINE std::size_t NumTrailingZeros(std::uint64_t value) {
  DEBUG_ASSERT(value != 0);
#if defined(_MSC_VER)
  unsigned long index;
  _BitScanForward64(&index, value);
  return static_cast<std::size_t>(index);
#elif defined(__GNUC__) || defined(__clang__)
  return static_cast<std::size_t>(__builtin_ctzl(value));
#else
  for (std::uint64_t trailing_index = 0; trailing_index < 64; trailing_index++) {
    if ((value & (std::uint64_t(1) << trailing_index)) != std::uint64_t(0)) {
      return trailing_index;
    }
  }
  // The value has no bits set, this can never be reached.
  return 64;
#endif
}

inline Optional<std::int64_t> TryParseIntegerString(const char* string) {
  char* endptr;
  std::int64_t result = std::strtol(string, &endptr, 10);
  if (*endptr != '\0') {
    return std::nullopt;
  } else {
    return result;
  }
}

inline Hash RandomHash() {
  Hash message_hash;
  GenerateRandomBytes(message_hash);
  return message_hash;
}

inline Hash NonRandomHash(std::uint64_t seed) {
  Hash message_hash;
  GenerateNonRandomBytes(seed, message_hash);
  return message_hash;
}

template <typename T>
inline T GenerateRandomValue() {
  if constexpr (std::is_same_v<T, bool>) {
    // Booleans must be 0 or 1.
    return GenerateRandomValue<std::uint8_t>() % 2 == 0;
  }

  static_assert(std::is_trivially_copyable_v<T>);
  T value;
  GenerateRandomBytes(Span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(&value), sizeof(T)));
  return value;
}

template <typename T>
inline T GenerateNonRandomValue(std::uint64_t seed) {
  if constexpr (std::is_same_v<T, bool>) {
    // Booleans must be 0 or 1.
    return GenerateNonRandomValue<std::uint8_t>(seed) % 2 == 0;
  }

  static_assert(std::is_trivially_copyable_v<T>);
  T value;
  GenerateNonRandomBytes(seed,
                         Span<std::uint8_t>(reinterpret_cast<std::uint8_t*>(&value), sizeof(T)));
  return value;
}

std::default_random_engine& RandomGenerator();

template <typename Generator = std::default_random_engine>
double RandomDouble(double min, double max, Generator& generator = RandomGenerator()) {
  std::uniform_real_distribution<double> distribution(min, max);
  return distribution(generator);
}

// This is an inclusive range.
template <typename T, typename Generator = std::default_random_engine>
inline T RandomInteger(T min = std::numeric_limits<T>::min(), T max = std::numeric_limits<T>::max(),
                       Generator& generator = RandomGenerator()) {
  std::uniform_int_distribution<T> distribution(min, max);
  return distribution(generator);
}

// This is an inclusive range.
template <typename T>
inline T NonRandomInteger(std::uint64_t seed, T min = std::numeric_limits<T>::min(),
                          T max = std::numeric_limits<T>::max()) {
  std::mt19937_64 generator(seed);
  std::uniform_int_distribution<T> distribution(min, max);
  return distribution(generator);
}

inline constexpr bool IsLittleEndian() {
  return absl::little_endian::IsLittleEndian();
}

FORCE_INLINE void PrefetchToL1Cache(const void* address) {
  _mm_prefetch(address, _MM_HINT_T0);
}

FORCE_INLINE void PrefetchToL2Cache(const void* address) {
  _mm_prefetch(address, _MM_HINT_T1);
}

FORCE_INLINE void PrefetchToL3Cache(const void* address) {
  _mm_prefetch(address, _MM_HINT_T2);
}

template <std::size_t NumBytes>
FORCE_INLINE void PrefetchByteRangeToL1Cache(const void* address) {
  for (std::size_t i = 0; i < NumBytes; i += 64) {
    PrefetchToL1Cache(reinterpret_cast<const char*>(address) + i);
  }
}

template <typename T>
FORCE_INLINE void PrefetchFullTypeToL1Cache(const T& value) {
  for (std::size_t i = 0; i < sizeof(T); i += 64) {
    PrefetchToL1Cache(reinterpret_cast<const char*>(&value) + i);
  }
}

template <typename T>
FORCE_INLINE void PrefetchFullTypeToL2Cache(const T& value) {
  for (std::size_t i = 0; i < sizeof(T); i += 64) {
    PrefetchToL2Cache(reinterpret_cast<const char*>(&value) + i);
  }
}

template <typename T>
FORCE_INLINE void PrefetchFullTypeToL3Cache(const T& value) {
  for (std::size_t i = 0; i < sizeof(T); i += 64) {
    PrefetchToL3Cache(reinterpret_cast<const char*>(&value) + i);
  }
}

FORCE_INLINE void AssemblyMarker() {
  asm("nop");
  asm("nop");
  asm("nop");
  asm("nop");
}

bool PinThreadToCores(const std::vector<std::size_t>& cores);
void AddInterruptHandler(void (*handler)(int));
void AddTerminateHandler(void (*handler)(int));
void DisableSIGPIPE();

template <typename Func>
inline void ParallelForEachOnNewThreads(std::size_t num_threads, Func&& func) {
  std::vector<std::thread> threads;
  for (std::size_t i = 0; i < num_threads; i++) {
    threads.emplace_back([&func, i] { func(i); });
  }
  for (auto& thread : threads) {
    thread.join();
  }
}

// This will fork this process and call `func` in `num_processes` separate child processes. If any
// child exits non-zero, the parent process will exit with an error. This function will not return
// until all child processes have finished.
//
// This should only be used if you require process isolation or are working with a library that has
// static state (e.g. libfuzzer). Most use cases can use `ParallelForEachOnNewThreads`.
void ParallelForEachInNewProcesses(std::size_t num_processes,
                                   std::function<void(std::size_t)> func);

template <typename Vector, typename Object>
inline bool VectorContainsElement(const Vector& vector, const Object& object) {
  return std::find(vector.begin(), vector.end(), object) != vector.end();
}

template <typename T>
inline T IntCeilDiv(T numerator, T denominator) {
  return (numerator + denominator - 1) / denominator;
}

template <typename Collection>
inline std::string CollectionToString(const Collection& collection) {
  std::stringstream os;
  os << "[";
  for (const auto& val : collection) {
    os << val << ", ";
  }
  os << "]";
  return os.str();
}

template <typename T>
inline std::ostream& operator<<(std::ostream& os, const UnorderedSet<T>& value) {
  os << "[";
  for (const auto& val : value) {
    os << val << ", ";
  }
  os << "]";
  return os;
}

template <typename T>
inline std::ostream& operator<<(std::ostream& os, const OrderedSet<T>& value) {
  os << "[";
  for (const auto& val : value) {
    os << val << ", ";
  }
  os << "]";
  return os;
}

template <typename T>
inline std::ostream& operator<<(std::ostream& os, const std::vector<T>& value) {
  os << "[";
  for (const auto& val : value) {
    os << val << ", ";
  }
  os << "]";
  return os;
}

template <typename A, typename B>
inline std::ostream& operator<<(std::ostream& os, const std::pair<A, B>& value);

template <typename T>
inline std::ostream& operator<<(std::ostream& os, const Optional<T>& value) {
  if (value) {
    os << "Set(";
    operator<<(os, *value);
    os << ")";
  } else {
    os << "nil";
  }
  return os;
}

template <typename A, typename B>
inline std::ostream& operator<<(std::ostream& os, const std::pair<A, B>& value) {
  os << "{";
  operator<<(os, value.first);
  os << ", ";
  operator<<(os, value.second);
  os << "}";
  return os;
}

template <typename Func>
inline double TimeMethodSeconds(Func&& func) {
  auto start_time = MonotonicClock::now();
  func();
  auto end_time = MonotonicClock::now();
  return std::chrono::duration<double>(end_time - start_time).count();
}

template <typename... Ts>
inline void GetDefaultVariantFromTypeIndex(std::size_t i, std::variant<Ts...>& output) {
  RELEASE_ASSERT(i < sizeof...(Ts));
  static const std::variant<Ts...> table[] = {Ts{}...};
  output = table[i];
}

template <std::size_t FromIndex, std::size_t NumElements, typename Visitor, typename OnBadIndex>
FORCE_INLINE auto VisitIndexHelper(std::size_t index, Visitor&& visitor,
                                   OnBadIndex&& on_bad_index) {
  if (index == FromIndex) {
    // This is our element. Call the visitor.
    return visitor.template operator()<FromIndex>();
  } else if constexpr (FromIndex + 1 < NumElements) {
    // Try the next element.
    return VisitIndexHelper<FromIndex + 1, NumElements, Visitor, OnBadIndex>(
        index, std::move(visitor), std::move(on_bad_index));
  } else {
    // This index is outside of the valid range.
    return on_bad_index();
  }
}

// This takes a runtime index, and dispatches into a compile time visitor, which has a compile time
// index.
//
// This can be used to, for example, dispatch into a tuple or variant element based on an index.
//
// Can be used like so:
//
// ```
// using MyTuple = std::tuple<int, double, float>;
//
// return VisitIndex<3>(index, []<std::size_t Index>() -> std::size_t {
//         return sizeof(std::tuple_element_t<Index, MyTuple>);
//     }, []() -> std::size_t {
//         // This is called if the index is out of range.
//         return 0;
//     });
// ```
template <std::size_t NumElements, typename Visitor, typename OnBadIndex>
inline auto VisitIndex(std::size_t index, Visitor&& visitor, OnBadIndex&& on_bad_index) {
  return VisitIndexHelper<0, NumElements, Visitor>(index, std::move(visitor),
                                                   std::move(on_bad_index));
}

template <typename T>
inline void HashCombine(std::size_t& seed, const T& v) {
  seed ^= std::hash<T>{}(v) + 0x9e3779b9 + (seed << 6) + (seed >> 2);
}

template <typename T>
bool inline BinarySearch(const std::vector<T>& vec, T const& item) {
  return std::binary_search(vec.begin(), vec.end(), item);
}

template <typename T>
typename std::vector<T>::iterator inline InsertIntoSortedVector(std::vector<T>& vec,
                                                                T const& item) {
  return vec.insert(std::upper_bound(vec.begin(), vec.end(), item), item);
}

template <typename Dur>
inline double DurationToDoubleSeconds(Dur duration) {
  return std::chrono::duration<double>(duration).count();
}

template <typename Dur>
inline UnixTimestampMillis DurationToUnixSeconds(Dur duration) {
  return std::chrono::duration_cast<std::chrono::seconds>(duration).count();
}

template <typename Dur>
inline UnixTimestampMillis DurationToUnixMillis(Dur duration) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
}

template <typename Dur>
inline std::uint64_t DurationToUnixMicros(Dur duration) {
  return std::chrono::duration_cast<std::chrono::microseconds>(duration).count();
}

template <typename Dur>
inline std::uint64_t DurationToUnixNanos(Dur duration) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
}

template <typename Dur>
inline std::uint64_t DurationToApproximateCycles(Dur duration) {
  // Assume roughly 3 cycles per nanoseconds.
  return DurationToUnixNanos(duration) * 3;
}

template <typename TimePoint>
inline UnixTimestampMillis TimePointToUnixMillis(TimePoint time_point) {
  return DurationToUnixMillis(time_point.time_since_epoch());
}

inline RealClock::time_point UnixMillisToTimePoint(UnixTimestampMillis millis) {
  return RealClock::time_point{std::chrono::milliseconds{millis}};
}

inline RealClock::duration UnixMillisToDuration(UnixTimestampMillis millis) {
  return RealClock::duration{std::chrono::milliseconds{millis}};
}

template <typename TimePoint>
inline std::uint64_t TimePointToUnixSeconds(TimePoint time_point) {
  return std::chrono::duration_cast<std::chrono::seconds>(time_point.time_since_epoch()).count();
}

template <typename TimePoint>
inline std::uint64_t TimePointToUnixMicros(TimePoint time_point) {
  return std::chrono::duration_cast<std::chrono::microseconds>(time_point.time_since_epoch())
      .count();
}

template <typename TimePoint>
inline std::uint64_t TimePointToUnixNanos(TimePoint time_point) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(time_point.time_since_epoch())
      .count();
}

template <typename T, std::size_t Alignment>
class AlignedAllocator {
public:
  // The following will be the same for virtually all allocators.
  typedef T* pointer;
  typedef const T* const_pointer;
  typedef T& reference;
  typedef const T& const_reference;
  typedef T value_type;
  typedef std::size_t size_type;
  typedef ptrdiff_t difference_type;

  T* address(T& r) const {
    return &r;
  }

  const T* address(const T& s) const {
    return &s;
  }

  ALLOW_OVERFLOW std::size_t max_size() const {
    // The following has been carefully written to be independent of
    // the definition of size_t and to avoid signed/unsigned warnings.
    return (static_cast<std::size_t>(0) - static_cast<std::size_t>(1)) / sizeof(T);
  }

  // The following must be the same for all allocators.
  template <typename U>
  struct rebind {
    typedef AlignedAllocator<U, Alignment> other;
  };

  bool operator!=(const AlignedAllocator& other) const {
    return !(*this == other);
  }

  void construct(T* const p, const T& t) const {
    void* const pv = static_cast<void*>(p);

    new (pv) T(t);
  }

  void destroy(T* const p) const {
    p->~T();
  }

  // Returns true if and only if storage allocated from *this
  // can be deallocated from other, and vice versa.
  // Always returns true for stateless allocators.
  bool operator==(const AlignedAllocator& other) const {
    return true;
  }

  // Default constructor, copy constructor, rebinding constructor, and destructor.
  // Empty for stateless allocators.
  AlignedAllocator() {}

  AlignedAllocator(const AlignedAllocator&) {}

  template <typename U>
  AlignedAllocator(const AlignedAllocator<U, Alignment>&) {}

  ~AlignedAllocator() {}

  // The following will be different for each allocator.
  T* allocate(const std::size_t n) const {
    // The return value of allocate(0) is unspecified.
    // Mallocator returns NULL in order to avoid depending
    // on malloc(0)'s implementation-defined behavior
    // (the implementation can define malloc(0) to return NULL,
    // in which case the bad_alloc check below would fire).
    // All allocators can return NULL in this case.
    if (n == 0) {
      return NULL;
    }

    // All allocators should contain an integer overflow check.
    // The Standardization Committee recommends that std::length_error
    // be thrown in the case of integer overflow.
    if (n > max_size()) {
      throw std::length_error("AlignedAllocator<T>::allocate() - Integer overflow.");
    }

    // Mallocator wraps malloc().
    void* const pv = _mm_malloc(n * sizeof(T), Alignment);

    // Allocators should throw std::bad_alloc in the case of memory allocation failure.
    if (pv == NULL) {
      throw std::bad_alloc();
    }

    return static_cast<T*>(pv);
  }

  void deallocate(T* const p, const std::size_t n) const {
    _mm_free(p);
  }

  // The following will be the same for all allocators that ignore hints.
  template <typename U>
  T* allocate(const std::size_t n, const U* /* const hint */) const {
    return allocate(n);
  }

  // Allocators are not required to be assignable, so
  // all allocators should have a private unimplemented
  // assignment operator. Note that this will trigger the
  // off-by-default (enabled under /Wall) warning C4626
  // "assignment operator could not be generated because a
  // base class assignment operator is inaccessible" within
  // the STL headers, but that warning is useless.
private:
  AlignedAllocator& operator=(const AlignedAllocator&);
};

using IsRunningFlag = std::atomic_bool;

// This spawns a pthread with a dynamic stack size, and will join the thread before getting
// destroyed.
struct DynamicStackRawThread {
  DynamicStackRawThread(std::uint64_t stack_size_bytes, std::function<void()> func);
  ~DynamicStackRawThread();

  NON_COPYABLE_OR_MOVABLE(DynamicStackRawThread);

  void SetThreadName(const std::string& name);
  void Join();
  static bool CurrentThreadIsMainThread();
  static std::size_t GetCurrentThreadStackSize();

private:
  std::recursive_mutex join_lock;
  pthread_t thread;
  bool has_joined = false;
  std::function<void()> func;
};

// Our execution thread runs EVM execution, which can end up recursing up to 1024 EVM call
// frames. When this happens in release mode, our stack is under 1MB, but in debug mode, this
// can grow into the low hundreds of megabytes.
//
// In order to support this, and be extra safe, we set a 1GB stack for the execution core alone.
// This uses 4KB pages, so although this is a high virtual memory allocation, the resident
// memory will only be allocated for the actual used stack amount. We don't set this extremely
// high to support Linux setups that don't allow too much over-commit.
//
// We keep this value accessible in a root header, as it needs to be used by any location in the
// code wanting to spawn a thread to run the TransactionExecutor (who asserts their stack size
// equals this).
static constexpr std::size_t kExecutionThreadStackSize = 1ull * 1024 * 1024 * 1024;

struct BackgroundThread {
  // Function should exit when the passed in atomic bool is false.
  template <typename Function>
    requires std::invocable<Function, IsRunningFlag&>
  BackgroundThread(const std::string& name, Function&& in_function,
                   std::uint64_t stack_size = 64ull * 1024 * 1024) {
    // Linux limits the size of the thread name to 16 characters including the null terminator.
    if (name.length() > 15) {
      spdlog::critical("Thread name {} must be under 16 characters.", name);
      RELEASE_ASSERT(name.length() <= 15);
    }

    background_thread = std::make_unique<DynamicStackRawThread>(
        stack_size,
        [this, function = std::forward<Function>(in_function)]() { function(running); });
    background_thread->SetThreadName(name);
  }

  ~BackgroundThread() {
    Stop();
  }

  void Stop() {
    // Stop the task.
    running = false;

    // And join the thread.
    background_thread->Join();
  }

  const IsRunningFlag& IsRunning() const {
    return running;
  }

  void SignalStopRunning() {
    running = false;
  }

private:
  IsRunningFlag running = true;
  std::unique_ptr<DynamicStackRawThread> background_thread;
};

// This will run a given lambda at a fixed interval, until the object is destructed.
struct BackgroundInterval {
  template <typename Function>
  BackgroundInterval(const std::string& name, MonotonicClock::duration interval,
                     Function&& in_function, std::uint64_t stack_size = 64ull * 1024 * 1024) {
    // Linux limits the size of the thread name to 16 characters including the null terminator.
    if (name.length() > 15) {
      spdlog::critical("Thread name {} must be under 16 characters.", name);
      RELEASE_ASSERT(name.length() <= 15);
    }

    background_thread = std::make_unique<DynamicStackRawThread>(
        stack_size, [this, interval, function = std::forward<Function>(in_function)]() {
          while (true) {
            std::unique_lock<std::mutex> unique_lock{lock};
            if (condition_variable.wait_for(unique_lock, interval, [this] { return stopped; })) {
              break;
            }
            function();
          }
        });
    background_thread->SetThreadName(name);
  }

  ~BackgroundInterval() {
    Stop();
  }

  void Stop() {
    {
      std::lock_guard guard{lock};
      stopped = true;
    }
    condition_variable.notify_one();
    background_thread.reset();
  }

private:
  std::mutex lock;
  std::condition_variable condition_variable;
  bool stopped = false;
  std::unique_ptr<DynamicStackRawThread> background_thread;
};

template <typename T>
struct IndexAllocator {
  T AllocateIndex() {
    if (!free_indices.empty()) {
      T index = free_indices.back();
      free_indices.pop_back();
      return index;
    } else {
      return next_index++;
    }
  }

  void FreeIndex(T index) {
    free_indices.emplace_back(index);
  }

  std::size_t NumAllocatedIndices() const {
    DEBUG_ASSERT(next_index >= free_indices.size());
    return next_index - free_indices.size();
  }

private:
  std::vector<T> free_indices;
  T next_index = 0;
};

// A wrapper around `std::atomic<T>` which is movable.
// The movable behaviour is to store the current value in the given value.
template <typename T>
struct MovableAtomic {
  std::atomic<T> value;

  MovableAtomic() : value{} {}
  MovableAtomic(T value) : value{value} {}
  MovableAtomic(const MovableAtomic&) = delete;
  MovableAtomic(MovableAtomic&& other) noexcept
  : value{other.value.load(std::memory_order_seq_cst)} {}
  MovableAtomic& operator=(const MovableAtomic&) = delete;
  MovableAtomic& operator=(MovableAtomic<T>&& other) noexcept {
    value = other.value.load(std::memory_order_seq_cst);
    return *this;
  }
};

// A wrapper around `std::atomic<T>` which is copyable and movable.
// The copyable behaviour is to store the current value in the given value.
template <typename T>
struct CopyableAtomic {
  std::atomic<T> value;

  CopyableAtomic() : value{} {}
  CopyableAtomic(T value) : value{value} {}
  CopyableAtomic(const CopyableAtomic& other)
  : value{other.value.load(std::memory_order_seq_cst)} {}
  CopyableAtomic(CopyableAtomic&& other) noexcept
  : value{other.value.load(std::memory_order_seq_cst)} {}
  CopyableAtomic& operator=(const CopyableAtomic& other) {
    value = other.value.load(std::memory_order_seq_cst);
    return *this;
  }
  CopyableAtomic& operator=(CopyableAtomic<T>&& other) noexcept {
    value = other.value.load(std::memory_order_seq_cst);
    return *this;
  }
};

// This is a wrapper around std::barrier which lets a different lambda be passed in for each arrive
// and wait. The lambda from the first worker is the one which gets fired once all workers reach the
// barrier.
struct LambdaThreadBarrier {
  explicit LambdaThreadBarrier(std::size_t num_workers)
  : num_workers{num_workers}
  , barrier{static_cast<std::int64_t>(num_workers), [this] { BarrierCompleted(); }} {}

  NON_COPYABLE_OR_MOVABLE(LambdaThreadBarrier);

  // If `StopAllThreads` is called while any worker is waiting, the callback will not be called for
  // all current and future calls to ArriveAndWait.
  template <typename Func>
  void ArriveAndWait(std::size_t worker_index, Func&& func) {
    if (has_been_stopped) {
      // This barrier has already been stopped. Return without calling the callback.
      return;
    }

    // Mark that this worker is now waiting.
    num_waiting_workers++;

    if (worker_index == 0) {
      // The first worker is the one which sets the on completed callback.
      DEBUG_ASSERT(!next_on_completed_callback);
      next_on_completed_callback.emplace(std::move(func));

      // Add a memory barrier, to force the callback to be read by other threads.
      std::atomic_thread_fence(std::memory_order_release);

      // And then after setting the completed callback, it arrives and waits on the std::barrier.
      barrier.arrive_and_wait();
    } else {
      // The other workers just arrive and wait directly. For the BarrierCompleted() to fire, the
      // first worker must have called `arrive_and_wait`, and therefore must have set the on
      // completed callback.
      barrier.arrive_and_wait();
    }

    // Mark that this worker is no longer waiting.
    num_waiting_workers--;
  }

  void StopBarrier() {
    // Mark the thread barrier as stopped. This will stop future threads waiting.
    RELEASE_ASSERT(!has_been_stopped);
    has_been_stopped = true;

    if (num_waiting_workers == 0) {
      // No threads are waiting. Nothing to do.
      return;
    }

    // Then "arrive" for all non waiting threads. This will unblock the waiting threads, and the
    // completion callback will pick up that the barrier has been stopped, and not fire the
    // callback.
    RELEASE_ASSERT(num_waiting_workers <= num_workers);
    (void)barrier.arrive(num_workers - num_waiting_workers);
  }

private:
  std::size_t num_workers;
  std::atomic_bool has_been_stopped = false;
  std::barrier<std::function<void()>> barrier;
  Optional<std::function<void()>> next_on_completed_callback;
  std::atomic_uint64_t num_waiting_workers = 0;

  void BarrierCompleted() {
    if (has_been_stopped) {
      // The thread barrier has been stopped, so we should not call the callback.
      return;
    }

    // Add a memory fence to force the callback to be visible on this thread.
    std::atomic_thread_fence(std::memory_order_acquire);

    // For this to fire, all workers have called `arrive_and_wait`, including the first worker. This
    // means the on completed callback must have been set. Fire this callback.
    DEBUG_ASSERT(next_on_completed_callback);
    (*next_on_completed_callback)();

    // And then reset the on completed callback for next time.
    next_on_completed_callback.reset();
  }
};

template <typename T>
struct alignas(64) CacheAlignedAtomic {
  std::atomic<T> value;

  CacheAlignedAtomic() : value(T()) {}
  CacheAlignedAtomic(T value) : value{value} {}

private:
  MAYBE_UNUSED std::array<std::uint8_t, 64 - sizeof(T)> padding;
};

template <typename T>
struct AtomicPromise {
  template <typename... Args>
  void Finish(Args&&... args) {
    DEBUG_ASSERT(!is_finished);

    // Construct the value.
    value.emplace(std::forward<Args>(args)...);

    // And then mark as finished after we have finished the value set.
    is_finished.store(true, std::memory_order_release);
  }

  bool IsFinished() const {
    return is_finished.load(std::memory_order_acquire);
  }

  operator bool() {
    return IsFinished();
  }

  T& operator*() {
    DEBUG_ASSERT(IsFinished());
    return value.operator*();
  }

  const T& operator*() const {
    DEBUG_ASSERT(IsFinished());
    return value.operator*();
  }

  T* operator->() {
    DEBUG_ASSERT(IsFinished());
    return value.operator->();
  }

  const T* operator->() const {
    DEBUG_ASSERT(IsFinished());
    return value.operator->();
  }

  // This must not be called concurrently with any other methods.
  void ResetThreadUnsafe() {
    value.reset();
    is_finished = false;
  }

private:
  Optional<T> value;
  std::atomic_bool is_finished = false;
};

struct FileWriter {
  explicit FileWriter(const std::string& file_path) : file_path{file_path} {
    stream = std::ofstream(file_path, std::ofstream::binary);
    RELEASE_ASSERT(stream.is_open());
  }

  void Close() {
    stream.close();
  }

  std::size_t GetNumBytesWritten() const {
    return num_bytes_written;
  }

  void AddData(ByteSpanConst data) {
    stream.write(reinterpret_cast<const char*>(data.data()), data.size());
    num_bytes_written += data.size();
  }

  template <typename T>
  void AddStaticType(const T& value) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    AddData(Span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)));
  }

  template <typename T>
  void AddStaticTypeSpan(Span<const T> values) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    AddData(Span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(values.data()),
                                     values.size() * sizeof(T)));
  }

private:
  std::string file_path;
  std::ofstream stream;
  std::size_t num_bytes_written = 0;
};

struct HashedFileWriter {
  explicit HashedFileWriter(const std::string& file_path) : file_path{file_path} {
    stream = std::ofstream(file_path, std::ofstream::binary);
    RELEASE_ASSERT(stream.is_open());
  }

  ~HashedFileWriter() {
    // The `HashedFileWriter` must be finalised before it is destroyed.
    RELEASE_ASSERT(finalised);
  }

  NON_COPYABLE_OR_MOVABLE(HashedFileWriter);

  void Close() {
    stream.close();
  }

  void AddData(ByteSpanConst data) {
    DEBUG_ASSERT(!finalised);
    stream.write(reinterpret_cast<const char*>(data.data()), data.size());
    hasher.AddData(data);
  }

  template <typename T>
  void AddStaticType(const T& value) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    AddData(Span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)));
  }

  template <typename T>
  void AddStaticTypeSpan(Span<const T> values) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    AddData(Span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(values.data()),
                                     values.size() * sizeof(T)));
  }

  Hash Finalise() {
    stream.close();
    finalised = true;
    return hasher.Finalise();
  }

private:
  std::string file_path;
  std::ofstream stream;
  StreamingBLAKE3 hasher;
  bool finalised = false;
};

struct FileReader {
  explicit FileReader(const std::string& file_path) {
    stream = std::ifstream(file_path, std::ofstream::binary);
    RELEASE_ASSERT(stream.is_open());

    // Load the file size.
    stream.seekg(0, std::ios::end);
    total_size = stream.tellg();
    stream.seekg(0, std::ios::beg);
  }

  std::size_t GetBytesRemaining() {
    return total_size - stream.tellg();
  }

  bool HasMoreData() {
    return stream.peek() != EOF;
  }

  void SkipBytes(std::size_t num_bytes) {
    stream.seekg(static_cast<std::size_t>(stream.tellg()) + num_bytes);
  }

  // The given vector will be resized to the number of bytes read.
  void ReadUnsizedData(std::vector<std::uint8_t>& output) {
    stream.read(reinterpret_cast<char*>(output.data()), output.size());
    output.resize(stream.gcount());
  }

  bool ReadSizedData(ByteSpan output) {
    stream.read(reinterpret_cast<char*>(output.data()), output.size());
    return stream.gcount() == output.size();
  }

  template <typename T>
  bool ReadStaticType(T& value) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    return ReadSizedData(ByteSpan(reinterpret_cast<std::uint8_t*>(&value), sizeof(T)));
  }

  template <typename T>
  bool ReadStaticTypeSpan(Span<T> values) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    return ReadSizedData(
        ByteSpan(reinterpret_cast<std::uint8_t*>(values.data()), values.size() * sizeof(T)));
  }

private:
  friend struct StorageDatabase;
  std::ifstream stream;
  std::streampos total_size;
};

// This is a fast mutex drop in replacement which optimistically spins for some iterations, but then
// loops with a scheduler yield, so this is safe - it will not starve out the thread wishing to
// release the lock.
//
// This is adapted from https://rigtorp.se/spinlock/.
struct FastLock {
  std::atomic<bool> lock_ = {false};

  void lock() noexcept {
    for (;;) {
    try_aquire:
      // Optimistically assume the lock is free on the first try.
      if (LIKELY(!lock_.exchange(true, std::memory_order_acquire))) {
        return;
      }

      // The lock is not free. Spin for 1024 iterations, emitting a PAUSE instruction between each
      // loop in order to help not starve the other hyperthread on this core, should one exist.
      //
      // We only read the value, to avoid cache misses.
      constexpr std::size_t kNumSpins = 1024;
      for (std::size_t i = 0; i < kNumSpins; i++) {
        if (lock_.load(std::memory_order_relaxed)) {
          // The lock is still taken. Issue X86 PAUSE or ARM YIELD instruction to reduce
          // contention between hyper-threads
          __builtin_ia32_pause();
        } else {
          // The lock is now free. Try the loop again.
          goto try_aquire;
        }
      }

      // The lock is still not free. Loop until it is, yielding the thread back to the scheduler in
      // each iteration.
      while (lock_.load(std::memory_order_relaxed)) {
        std::this_thread::yield();
      }
    }
  }

  bool try_lock() noexcept {
    // First do a relaxed load to check if lock is free in order to prevent
    // unnecessary cache misses if someone does while(!try_lock())
    return !lock_.load(std::memory_order_relaxed) &&
        !lock_.exchange(true, std::memory_order_acquire);
  }

  void unlock() noexcept {
    lock_.store(false, std::memory_order_release);
  }
};

// This is a drop in replacement for std::mutex which is fair - the threads will acquire the lock in
// the order they called `lock`. Adapted from https://gist.github.com/yohhoy/6018695.
class FairMutex {
  std::mutex mtx;
  std::condition_variable cv;
  std::uint64_t next, curr;

public:
  FairMutex() : next(0), curr(0) {}
  ~FairMutex() = default;

  NON_COPYABLE_OR_MOVABLE(FairMutex)

  void lock() {
    std::unique_lock lk(mtx);
    std::uint64_t self = next++;
    cv.wait(lk, [&] { return (self == curr); });
  }

  bool try_lock() {
    std::lock_guard lk(mtx);
    if (next != curr) {
      return false;
    }
    ++next;
    return true;
  }

  void unlock() {
    std::lock_guard lk(mtx);
    ++curr;
    cv.notify_all();
  }
};

template <typename T>
struct CachedVector {
  FORCE_INLINE T& push_back_and_get_cached() {
    // Increment the number of elements.
    num_elements++;

    if (LIKELY(num_elements <= vector.size())) {
      // We already have space for this new element. Return a reference to the existing value.
      return vector[num_elements - 1];
    } else {
      return [&] NO_INLINE -> T& {
        // We do not have enough space in our vector. Add a new element directly.
        vector.emplace_back();

        // And return a reference to it.
        return vector.back();
      }();
    }
  }

  FORCE_INLINE void resize(std::size_t new_size) {
    // Set the number of elements.
    num_elements = new_size;

    if (LIKELY(num_elements <= vector.size())) {
      // We already have space for this number of elements.
    } else {
      [&] NO_INLINE {
        // We do not have enough space in our vector. Resize the underlying vector.
        vector.resize(num_elements);
      }();
    }
  }

  template <typename... Args>
  FORCE_INLINE void emplace_back(Args&&... args) {
    push_back_and_get_cached() = T(std::forward<Args>(args)...);
  }

  FORCE_INLINE std::size_t size() const {
    return num_elements;
  }

  FORCE_INLINE bool empty() const {
    return num_elements == 0;
  }

  FORCE_INLINE void clear() {
    // Only set the number of elements to zero, so we re-use the vector next time.
    num_elements = 0;
  }

  FORCE_INLINE void pop_back() {
    DEBUG_ASSERT(num_elements > 0);
    num_elements--;
  }

  FORCE_INLINE T& front() {
    return (*this)[0];
  }

  FORCE_INLINE const T& front() const {
    return (*this)[0];
  }

  FORCE_INLINE T& back() {
    return (*this)[this->size() - 1];
  }

  FORCE_INLINE const T& back() const {
    return (*this)[this->size() - 1];
  }

  FORCE_INLINE T& operator[](std::size_t i) {
    return vector[i];
  }

  FORCE_INLINE const T& operator[](std::size_t i) const {
    return vector[i];
  }

  operator Span<T>() {
    return {&vector[0], num_elements};
  }

  operator Span<const T>() const {
    return {&vector[0], num_elements};
  }

  T* data() {
    return vector.data();
  }

  const T* data() const {
    return vector.data();
  }

  auto begin() {
    return vector.begin();
  }

  auto end() {
    return vector.begin() + num_elements;
  }

  auto begin() const {
    return vector.begin();
  }

  auto end() const {
    return vector.begin() + num_elements;
  }

private:
  std::vector<T> vector;
  std::size_t num_elements = 0;
};

}  // namespace somnia