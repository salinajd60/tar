#pragma once

#include "somnia/lib/enum.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/optional.h"
#include <fmt/chrono.h>
#include <fmt/core.h>
#include <spdlog/spdlog.h>
#include <chrono>

// This can be used to only evaluate the log parameters in debug mode, and when we have actually
// enabled the trace level.
#ifndef NDEBUG
#define LOG_TRACE(...)                                 \
  {                                                    \
    if (spdlog::get_level() <= spdlog::level::trace) { \
      spdlog::trace(__VA_ARGS__);                      \
    }                                                  \
  }
#else
#define LOG_TRACE(...) (void)0
#endif

namespace somnia {

namespace logging_detail {
// This is a type alias which lets us use SFINAE in fmt::formatter specialisations.
template <typename First, typename... Others>
using first_t = First;
}  // namespace logging_detail

// This is a type trait which is used to overload a custom fmt::formatter for arbitrary types.
template <typename T, typename O = void>
struct CustomLoggingTrait {
  static constexpr bool kIsEnabled = false;
};

// This enables custom formatting for user types which implement `FormatTo`. For example:
//
// ```
// struct MyTest {
//   std::uint32_t test1;
//   std::uint32_t test2;
//
//   template <class Output>
//   auto FormatTo(Output output) const {
//     return fmt::format_to(output, "1: {} 2: {}", test1, test2);
//   }
// };
// ```
template <typename T, typename O = void>
struct HasFormatToMethod : std::false_type {};
template <typename T>
struct HasFormatToMethod<T, std::void_t<decltype(&T::template FormatTo<std::string::iterator>)>>
: std::true_type {};
template <typename T>
struct CustomLoggingTrait<T, std::enable_if_t<HasFormatToMethod<T>::value>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const T& value, FormatContext& context) {
    return value.FormatTo(context.out());
  }
};

// This struct can be used to implement logging of a custom type which has an ostream overload
// operator. This is slower than FormatTo above, but can be used for compatibility.
//
// For example:
// ```
// struct MyTest {
//   std::uint32_t test1;
//   std::uint32_t test2;
// };
//
// inline std::ostream& operator<<(std::ostream& os, const MyTest& value) {
//   os << value.test1 << " " << value.test2;
//   return os;
// }
//
// template <>
// struct CustomLoggingTrait<MyTest> : OstreamCustomLogger<MyTest> {};
// ```
//
template <typename T>
struct OstreamCustomLogger {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const T& value, FormatContext& context) {
    // Stream the printed type into a string buffer, and then format that.
    std::ostringstream buffer;
    buffer << value;
    return fmt::formatter<std::string_view>{}.format(buffer.str(), context);
  }
};

// Add a formatter for enums, using magic_enum.
template <typename T>
struct CustomLoggingTrait<T, std::enable_if_t<std::is_enum<T>::value>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const T& value, FormatContext& context) {
    return fmt::formatter<std::string_view>{}.format(magic_enum::enum_name(value), context);
  }
};

// Add a formatter for BigInt256.
template <bool IsSigned>
struct CustomLoggingTrait<BigInt256<IsSigned>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const BigInt256<IsSigned>& value, FormatContext& context) {
    return fmt::format_to(context.out(), "{}", value.ToHexString());
  }
};

// Add a formatter for Optionals.
template <typename T>
  requires fmt::formattable<T>
struct CustomLoggingTrait<Optional<T>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const Optional<T>& value, FormatContext& context) {
    if (value) {
      return fmt::format_to(context.out(), "Some({})", *value);
    } else {
      return fmt::format_to(context.out(), "None");
    }
  }
};

// Add a formatter for maps.
template <typename T>
struct CustomLoggingTrait<T, std::enable_if_t<traits::IsMap<T>::value>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const T& collection, FormatContext& context) {
    auto it = fmt::format_to(context.out(), "[");
    auto collection_it = collection.begin();
    while (collection_it != collection.end()) {
      it = fmt::format_to(it, "{}: {}", collection_it->first, collection_it->second);
      ++collection_it;
      if (collection_it != collection.end()) {
        it = fmt::format_to(it, ", ");
      }
    }
    return fmt::format_to(it, "]");
  }
};

// Add a formatter for vectors.
template <typename T>
struct CustomLoggingTrait<T, std::enable_if_t<traits::IsVector<T>::value>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const T& collection, FormatContext& context) {
    auto it = fmt::format_to(context.out(), "[");
    auto collection_it = collection.begin();
    while (collection_it != collection.end()) {
      it = fmt::format_to(it, "{}", *collection_it);
      ++collection_it;
      if (collection_it != collection.end()) {
        it = fmt::format_to(it, ", ");
      }
    }
    return fmt::format_to(it, "]");
  }
};

// Add a formatter for dynamic slabs.
template <typename T>
struct CustomLoggingTrait<DynamicSlab<T>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const DynamicSlab<T>& collection, FormatContext& context) {
    auto it = fmt::format_to(context.out(), "[");
    auto collection_it = collection.begin();
    while (collection_it != collection.end()) {
      it = fmt::format_to(it, "{}", *collection_it);
      ++collection_it;
      if (collection_it != collection.end()) {
        it = fmt::format_to(it, ", ");
      }
    }
    return fmt::format_to(it, "]");
  }
};

// Specialise the formatter for a vector of bytes, to print out hex.
template <>
struct CustomLoggingTrait<std::vector<std::uint8_t>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const std::vector<std::uint8_t>& value, FormatContext& context) {
    return fmt::format_to(context.out(), "{}", BytesToHex(value));
  }
};
template <>
struct CustomLoggingTrait<DynamicSlab<std::uint8_t>> {
  static constexpr bool kIsEnabled = true;

  template <class FormatContext>
  static auto FormatTo(const DynamicSlab<std::uint8_t>& value, FormatContext& context) {
    return fmt::format_to(context.out(), "{}", BytesToHex(value));
  }
};

// Add the ostream formatter for bitsets.
template <std::size_t Size>
struct CustomLoggingTrait<std::bitset<Size>> : OstreamCustomLogger<std::bitset<Size>> {};

struct LoggingInitialiser {
  LoggingInitialiser();
  static void OverrideFormatter(std::size_t max_line_length);
};

static inline LoggingInitialiser kLoggingInitialiser;

// If the log file exceeds the maximum size, it will get rotated to a new file.
void DuplicateOutputToFile(std::string out_file_path,
                           std::uint64_t max_file_size = std::numeric_limits<std::uint64_t>::max());
void DisableLogging();
void DisableLogFormatting();

// Forwards logs to stderr instead of stdout. Useful for writing commands that can be used with
// scripts (i.e. where you want stdout to have a particular structure).
void OnlyLogToStderr();

}  // namespace somnia

// Specialise fmt::formatter for all types with a CustomLoggingTrait implementation.
template <typename T>
struct fmt::formatter<somnia::logging_detail::first_t<
    T, std::enable_if_t<somnia::CustomLoggingTrait<T>::kIsEnabled>>> {
  constexpr auto parse(fmt::format_parse_context& ctx) {
    return ctx.begin();
  }

  template <class FormatContext>
  auto format(const T& value, FormatContext& ctx) const {
    return somnia::CustomLoggingTrait<T>::FormatTo(value, ctx);
  }
};

// Specialise fmt::formatter to print fixed byte arrays as hex strings, for hashes and addresses.
template <std::size_t N>
struct fmt::formatter<std::array<std::uint8_t, N>> : fmt::formatter<std::string_view> {
  template <class FormatContext>
  auto format(const std::array<std::uint8_t, N>& value, FormatContext& ctx) const {
    return fmt::formatter<std::string_view>{}.format(somnia::BytesToHex(value), ctx);
  }
};

// Specialise fmt::formatter to print byte spans as hex strings.
template <>
struct fmt::formatter<somnia::ByteSpanConst> : fmt::formatter<std::string_view> {
  template <class FormatContext>
  auto format(const somnia::ByteSpanConst& value, FormatContext& ctx) const {
    return fmt::formatter<std::string_view>{}.format(somnia::BytesToHex(value), ctx);
  }
};

// This is the default maximum log line length, beyond which the output will be truncated.
constexpr std::size_t kDefaultMaxLineLength = 8 * 1024;

// Add our own `fatal` spdlog method, which logs a critical log and then exits the program.
// RELEASE_ASSERT should be used for actual assertions which require a stack trace / debugger
// triggering etc. This is intended for user-facing fatal errors, where we don't want a stack trace
// etc.
namespace spdlog {
template <typename... Args>
inline void fatal(format_string_t<Args...> fmt, Args&&... args) {
  // Log the message as critical.
  critical(fmt, std::forward<Args>(args)...);

  // And exit the program with exit code 1. We use quick_exit to avoid static destructors crashing
  // during exit. We don't use abort so that it is handled as a normal exit.
  std::quick_exit(1);
}
}  // namespace spdlog
