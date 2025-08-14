#pragma once

#include "somnia/lib/hex_utils.h"
#include "somnia/lib/json.h"
#include "somnia/lib/logging.h"
#include <glaze/glaze.hpp>
#include <spdlog/spdlog.h>

namespace somnia {
namespace json {

template <typename T>
NO_DISCARD inline bool TryDeserialiseJSON(std::string_view encoded_json, T& output) {
  constexpr glz::opts kReadGlazeOptions{.error_on_unknown_keys = false,
                                        .error_on_missing_keys = true};

  if (glz::read<kReadGlazeOptions>(output, encoded_json)) {
    // Parsing failed.
    return false;
  } else {
    // Parsing succeeded.
    return true;
  }
}

template <typename T>
inline void DeserialiseJSONChecked(std::string_view encoded_json, T& output) {
  constexpr glz::opts kReadGlazeOptions{.error_on_unknown_keys = false,
                                        .error_on_missing_keys = true};

  glz::error_ctx error = glz::read<kReadGlazeOptions>(output, encoded_json);
  if (error) {
    spdlog::fatal("Parsing JSON failed: {} {}", error.ec, glz::format_error(error, encoded_json));
  }
}

template <typename T>
inline void SerialiseJSON(T&& value, std::string& output) {
  constexpr glz::opts kWriteGlazeOptions{.skip_null_members = true};

  // Serialisation should not fail.
  auto error = glz::write<kWriteGlazeOptions>(std::forward<T>(value), output);
  RELEASE_ASSERT(!error);
  ALLOW_UNUSED(error);
}

template <typename T>
inline std::string SerialiseJSON(T&& value) {
  std::string json;
  SerialiseJSON(std::forward<T>(value), json);
  return json;
}

template <typename T>
inline std::string SerialiseJSONPretty(T&& value) {
  std::string json;
  constexpr glz::opts kWriteGlazeOptions{.skip_null_members = true, .prettify = true};
  auto error = glz::write<kWriteGlazeOptions>(std::forward<T>(value), json);
  RELEASE_ASSERT(!error);
  ALLOW_UNUSED(error);
  return json;
}

}  // namespace json
}  // namespace somnia

namespace glz::detail {

// We have patched glaze to allow us to selectively skip OmitEmptyOptional types if they are null.
template <typename T>
  requires(null_t<T>)
struct custom_skip_member<T> {
  static constexpr bool kIsCustom = true;
  static bool skip_member(const auto&) {
    // We always include nullable types by default.
    return false;
  }
};

template <typename T>
struct custom_skip_member<somnia::json::OmitEmptyOptional<T>> {
  static constexpr bool kIsCustom = true;
  static bool skip_member(const somnia::json::OmitEmptyOptional<T>& value) {
    // We skip omit empty optionals if they are not set.
    return !value.has_value();
  }
};

template <typename T>
struct from<JSON, somnia::json::Quantity<T>> {
  template <auto Opts>
  static void op(somnia::json::Quantity<T>& value, auto& ctx, auto&&... args) {
    // Read the hex string.
    std::string_view hex_string;
    read<JSON>::op<Opts>(raw_string_t(hex_string), ctx, args...);
    if (static_cast<bool>(ctx.error)) {
      return;
    }

    // And covert that to a quantity.
    value = somnia::json::Quantity<T>::FromQuantityHex(hex_string);
  }
};

template <typename T>
struct to<JSON, somnia::json::Quantity<T>> {
  template <auto Opts>
  static void op(const somnia::json::Quantity<T>& value, auto&&... args) noexcept {
    // Convert to a hex string.
    std::string_view hex = value.ToQuantityHexView();
    write<JSON>::op<Opts>(raw_string_t(hex), args...);
  }
};

template <>
struct from<JSON, somnia::json::RawJsonString> {
  template <auto Opts>
  static void op(somnia::json::RawJsonString& value, auto&&... args) {
    basic_raw_json<std::string&> raw_json_string{value.string};
    read<JSON>::op<Opts>(raw_json_string, args...);
  }
};

template <>
struct to<JSON, somnia::json::RawJsonString> {
  template <auto Opts>
  static void op(const somnia::json::RawJsonString& value, auto&&... args) noexcept {
    basic_raw_json<const std::string&> raw_json_string{value.string};
    write<JSON>::op<Opts>(raw_json_string, args...);
  }
};

template <>
struct from<JSON, somnia::json::RawJsonStringView> {
  template <auto Opts>
  static void op(somnia::json::RawJsonStringView& value, auto&&... args) {
    basic_raw_json<std::string_view&> raw_json_string{value.string};
    read<JSON>::op<Opts>(raw_json_string, args...);
  }
};

template <>
struct to<JSON, somnia::json::RawJsonStringView> {
  template <auto Opts>
  static void op(const somnia::json::RawJsonStringView& value, auto&&... args) noexcept {
    basic_raw_json<const std::string_view&> raw_json_string{value.string};
    write<JSON>::op<Opts>(raw_json_string, args...);
  }
};

template <typename T>
struct from<JSON, somnia::json::ListOrSingleItem<T>> {
  template <auto Opts>
  static void op(somnia::json::ListOrSingleItem<T>& value, auto&& ctx, auto&& it, auto&& end) {
    // Skip the whitespace.
    if (skip_ws<Opts>(ctx, it, end)) {
      return;
    }
    if (static_cast<bool>(ctx.error)) {
      return;
    }

    // Look at the first character to determine if this is a list.
    if (*it == '[') {
      // This is a list. Parse it as a list.
      read<JSON>::op<Opts>(value.list, ctx, it, end);
    } else {
      // This is not a list. Parse it as a single element.
      value.list.clear();
      T& element = value.list.emplace_back();
      read<JSON>::op<Opts>(element, ctx, it, end);
    }
  }
};

template <typename T>
struct to<JSON, somnia::json::ListOrSingleItem<T>> {
  template <auto Opts>
  static void op(const somnia::json::ListOrSingleItem<T>& value, auto&&... args) {
    // Encode the inner list.
    write<JSON>::op<Opts>(value.list, args...);
  }
};

template <typename... Items>
struct from<JSON, somnia::json::TupleOrFirstItem<Items...>> {
  template <auto Opts>
  static void op(somnia::json::TupleOrFirstItem<Items...>& value, auto&& ctx, auto&& it,
                 auto&& end) {
    // Skip the whitespace.
    if (skip_ws<Opts>(ctx, it, end)) {
      return;
    }
    if (static_cast<bool>(ctx.error)) {
      return;
    }

    // Look at the first character to determine if this is a list.
    if (*it == '[') {
      // This is a list. Parse it as a tuple.
      value.single_item = false;
      read<JSON>::op<Opts>(value.items, ctx, it, end);
    } else {
      // This is not a list. Reset the tuple to it's defaults, and then parse it as a single
      // element.
      value.single_item = true;
      value.items = std::tuple<Items...>();
      auto& first_element = std::get<0>(value.items);
      read<JSON>::op<Opts>(first_element, ctx, it, end);
    }
  }
};

template <typename... Items>
struct to<JSON, somnia::json::TupleOrFirstItem<Items...>> {
  template <auto Opts>
  static void op(somnia::json::TupleOrFirstItem<Items...>& value, auto&&... args) noexcept {
    if (value.single_item) {
      // Only serialise the first item as itself.
      write<JSON>::op<Opts>(std::get<0>(value.items), args...);
    } else {
      write<JSON>::op<Opts>(value.items, args...);
    }
  }
};

template <>
struct from<JSON, somnia::json::HexEncodedBytes> {
  template <auto Opts>
  static void op(somnia::json::HexEncodedBytes& value, auto& ctx, auto&&... args) {
    // Read the hex value.
    std::string_view hex_string;
    read<JSON>::op<Opts>(raw_string_t(hex_string), ctx, args...);
    if (static_cast<bool>(ctx.error)) {
      return;
    }

    // And covert that to a data.
    value = somnia::json::HexEncodedBytes::FromEncodedData(hex_string);
  }
};

template <>
struct to<JSON, somnia::json::HexEncodedBytes> {
  template <auto Opts>
  static void op(const somnia::json::HexEncodedBytes& value, auto&&... args) noexcept {
    // Convert to a hex string.
    std::string_view hex = value.ToEncodedDataView();
    write<JSON>::op<Opts>(raw_string_t(hex), args...);
  }
};

template <>
struct from<JSON, somnia::json::Base64EncodedBytes> {
  template <auto Opts>
  static void op(somnia::json::Base64EncodedBytes& value, auto& ctx, auto&&... args) {
    // Read the base64 value.
    std::string_view base64_string;
    read<JSON>::op<Opts>(raw_string_t(base64_string), ctx, args...);
    if (static_cast<bool>(ctx.error)) {
      return;
    }

    // And covert that to a data.
    value = somnia::json::Base64EncodedBytes::FromEncodedData(base64_string);
  }
};

template <>
struct to<JSON, somnia::json::Base64EncodedBytes> {
  template <auto Opts>
  static void op(const somnia::json::Base64EncodedBytes& value, auto&&... args) noexcept {
    // Convert to a base64 string.
    std::string_view base64 = value.ToEncodedDataView();
    write<JSON>::op<Opts>(raw_string_t(base64), args...);
  }
};

template <typename T>
struct from<JSON, somnia::json::FixedData<T>> {
  template <auto Opts>
  static void op(somnia::json::FixedData<T>& value, auto&& ctx, auto&&... args) {
    // Read the hex string.
    std::string_view hex_string;
    read<JSON>::op<Opts>(raw_string_t(hex_string), ctx, args...);
    if (static_cast<bool>(ctx.error)) {
      return;
    }

    // Try to parse it.
    if (UNLIKELY(!somnia::json::FixedData<T>::FromEncodedData(value, hex_string))) {
      // Report the error.
      ctx.error = error_code::parse_number_failure;
      return;
    }

    // Succeeded.
    return;
  }
};

template <typename T>
struct to<JSON, somnia::json::FixedData<T>> {
  template <auto Opts>
  static void op(const somnia::json::FixedData<T>& value, auto&&... args) {
    std::string_view hex = value.ToEncodedDataView();
    write<JSON>::op<Opts>(raw_string_t(hex), args...);
  }
};

// Implement fixed array encoding, which is encoded as hex data.
template <std::size_t Num>
struct from<JSON, std::array<std::uint8_t, Num>> {
  template <auto Opts>
  static void op(std::array<std::uint8_t, Num>& value, auto&& ctx, auto&&... args) {
    // Read the hex value.
    std::string_view hex_string;
    read<JSON>::op<Opts>(raw_string_t(hex_string), ctx, args...);
    if (UNLIKELY(static_cast<bool>(ctx.error))) {
      return;
    }

    // Check its size.
    if (hex_string.size() != 2 + 2 * value.size()) {
      ctx.error = error_code::parse_number_failure;
      return;
    }

    // Convert the hex to bytes.
    static thread_local std::vector<std::uint8_t> data;
    somnia::HexToBytes(hex_string, data);
    if (data.size() != sizeof(value)) {
      // Resize to the correct size.
      data.resize(sizeof(value));
    }

    // Copy into the value.
    memcpy(&value, data.data(), sizeof(value));
  }
};

template <std::size_t Num>
struct to<JSON, std::array<std::uint8_t, Num>> {
  template <auto Opts>
  static void op(const std::array<std::uint8_t, Num>& value, auto&&... args) noexcept {
    // Convert to a hex string.
    std::string_view hex = somnia::StaticTypeToHexView(value);
    write<JSON>::op<Opts>(raw_string_t(hex), args...);
  }
};

template <typename... Elements>
struct from<JSON, somnia::json::JSONVariant<Elements...>> {
  template <auto Opts>
  static void op(somnia::json::JSONVariant<Elements...>& value, auto&& ctx, auto&& it, auto&& end) {
    // Create a lambda that tries to decode a type, but can fail and not modify the input iterators.
    auto try_decode = [&](auto& v) {
      // Take copies of the iterators.
      auto it_copy = it;
      auto end_copy = end;

      // Run the decode.
      DEBUG_ASSERT(ctx.error == error_code::none);
      read<JSON>::op<Opts>(value.value, ctx, it_copy, end_copy);

      if (!static_cast<bool>(ctx.error)) {
        // This succeeded, update the iterators.
        it = it_copy;
        end = end_copy;
        return true;
      } else {
        // This failed. Leave the iterators and reset the error code to what it was before.
        ctx.error = error_code::none;
        return false;
      }
    };

    // First try and deserialise the inner variant directly. This will only succeed if glaze is able
    // to compile time deduce between the types.
    if (try_decode(value.value)) {
      // This succeeded, so no need to go through each type below.
      return;
    }

    // Glaze could not deduce the variant types directly, so try and decode each variant type in
    // order until we get a success.
    bool decoding_successful = false;
    somnia::ForEachTupleElement(
        std::tuple<std::type_identity<Elements>...>{}, [&](auto type_identity) {
          using ElementType = typename decltype(type_identity)::type;

          if (decoding_successful) {
            // A previous type has succeeded, so do nothing.
            return;
          }

          // Set the variant value to this element type.
          value.value = std::variant<Elements...>{std::in_place_type_t<ElementType>{}};

          // Then try and decode the value.
          if (try_decode(std::get<ElementType>(value.value))) {
            // This succeeded, so stop decoding future elements.
            decoding_successful = true;
          }
        });

    if (!decoding_successful) {
      // No type succeeded.
      ctx.error = error_code::parse_number_failure;
    } else {
      // A type succeeded.
      ctx.error = error_code::none;
    }
  }
};

template <typename... Elements>
struct to<JSON, somnia::json::JSONVariant<Elements...>> {
  template <auto Opts>
  static void op(const somnia::json::JSONVariant<Elements...>& value, auto&&... args) noexcept {
    // Serialise the inner variant directly, as glaze supports serialising any variant.
    write<JSON>::op<Opts>(value.value, args...);
  }
};

}  // namespace glz::detail