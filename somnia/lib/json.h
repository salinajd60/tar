#pragma once

#include "base64.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/traits.h"
#include <type_traits>

namespace somnia {
namespace json {

// A `Quantity` is encoded in big endian hexadecimal with all zeros stripped. It is the QUANTITY
// type in the ETH JSON RPC.
template <typename T>
struct Quantity {
  static_assert(somnia::traits::IsIntegral<T>);
  T value;

  Quantity() {}
  Quantity(T value) : value{value} {}

  operator T() const {
    return value;
  }

  T val() const {
    return value;
  }

  static Quantity FromQuantityHex(std::string_view hex) {
    // Load the big-endian hex into the value.
    T value = HexToArrayWithStrippedLeadingZeros<T>(hex);

    // Then swap endianness.
    value = SwapEndian(value);
    return value;
  }

  // This string_view is valid until the next call to this function.
  std::string_view ToQuantityHexView() const {
    static thread_local std::array<char, 2 + 2 * sizeof(T)> hex_data;
    if (value == 0) {
      // Zero is special cased to "0x0".
      return "0x0";
    }

    // Fill in the hex data.
    hex_data[0] = '0';
    hex_data[1] = 'x';

    // Then work from biggest byte first, skipping all leading zeros.
    static constexpr std::array<char, 16> hex_digits = {'0', '1', '2', '3', '4', '5', '6', '7',
                                                        '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    std::size_t cursor = 2;
    bool has_started = false;
    for (std::size_t i = 0; i < sizeof(T); i++) {
      std::uint8_t byte = *(reinterpret_cast<const std::uint8_t*>(&value) + sizeof(T) - 1 - i);
      if (!has_started && byte == 0) {
        // Skip this byte.
        continue;
      } else if (!has_started && byte < 16) {
        // Add a single digit and then start.
        hex_data[cursor++] = hex_digits[byte];
        has_started = true;
      } else {
        // This is a full byte, or we have started. Add the byte.
        has_started = true;
        hex_data[cursor++] = hex_digits[byte >> 4];
        hex_data[cursor++] = hex_digits[byte & 0xF];
      }
    }

    return std::string_view(&hex_data[0], cursor);
  }

  // Glaze has slightly weird behaviour with serialising/deserialising maps. As a JSON object can
  // only have string keys, glaze automatically adds quoted_t around whatever type you use for the
  // key, which means if you have a custom type that serialises to a string it will get two sets of
  // quotes (i.e. "\"value\"" instead of "value"). However, it doesn't do this for types which
  // satisfy the `glz::detail::str_t` type trait (e.g. std::string). So adding this method to our
  // custom type gives it the `str_t` type trait, which means it won't get double quoted. More
  // discussion here https://github.com/stephenberry/glaze/issues/1477
  // TODO: update blaze so we can make this explicit (after stephenberry/glaze#1483)
  operator std::string_view() const {
    return ToQuantityHexView();
  }

  bool operator==(const Quantity&) const = default;
  bool operator!=(const Quantity&) const = default;

  // This allows this type to be used in ordered maps.
  bool operator<(const Quantity& other) const {
    return value < other.value;
  }
};

template <typename T>
inline bool operator==(const Quantity<T>& a, const T& b) {
  return a.value == b;
}

template <typename T>
inline bool operator==(const T& a, const Quantity<T>& b) {
  return a == b.value;
}

// This is a type wrapper which can be used around an optional to not write out a null if the
// optional is not set.
template <typename T>
struct OmitEmptyOptional : Optional<T> {
  OmitEmptyOptional() = default;
  template <typename K>
  OmitEmptyOptional(K&& value) : Optional<T>(std::forward<K>(value)) {}
};

struct RawJsonString {
  std::string string;

  RawJsonString() = default;
  RawJsonString(std::string str) : string{std::move(str)} {}
  RawJsonString(std::string_view str) : string{std::move(str)} {}
  RawJsonString(const RawJsonString&) = default;
  RawJsonString(RawJsonString&&) = default;
  RawJsonString& operator=(const RawJsonString&) = default;
  RawJsonString& operator=(RawJsonString&&) = default;

  bool operator==(const RawJsonString&) const = default;
};

struct RawJsonStringView {
  std::string_view string;

  RawJsonStringView() = default;
  RawJsonStringView(const RawJsonStringView&) = default;
  RawJsonStringView(RawJsonStringView&&) = default;
  RawJsonStringView& operator=(const RawJsonStringView&) = default;
  RawJsonStringView& operator=(RawJsonStringView&&) = default;
  template <typename U>
  RawJsonStringView(U&& str) : string{str} {}
  operator std::string_view() {
    return string;
  }
};

// This will parse from either a list of type T, or a single element of type T. For example,
// ListOrSingleItem<Quantity<std::uint64_t>> will successfully parse from:
// * `"0x432"`
// * ["0x1", "0x343"]
// * []
//
// If it is a single item, `list` will contain just that item.
template <typename T>
struct ListOrSingleItem {
  std::vector<T> list;
};

// This will parse from either a std::tuple<Items...>, or a single element, not in an array, with a
// type of the first Item. For example, TupleOrSingleItem<std::string, bool> will successfully parse
// from:
// * `"0x432"`
// * ["0x1", true]
//
// If it is a single item, the remaining items will be default constructed.
template <typename First, typename... Items>
struct TupleOrFirstItem {
  std::tuple<First, Items...> items;
  bool single_item = false;

  TupleOrFirstItem() = default;
  TupleOrFirstItem(std::tuple<First, Items...> elements)
  : items{std::move(elements)}, single_item{false} {}
  TupleOrFirstItem(First first, Items... items)
    requires(sizeof...(Items) != 0)
  : items{std::move(first), std::move(items)...}, single_item{false} {}
  TupleOrFirstItem(First first) : items{std::move(first), Items()...}, single_item{true} {}
};

struct HexEncodedBytes {
  std::vector<std::uint8_t> data;

  static HexEncodedBytes FromEncodedData(std::string_view hex) {
    if (hex.size() % 2 != 0) {
      // The given hex data was not even. Strip the odd character.
      hex = {hex.data(), hex.size() - 1};
    }

    // Convert the hex to bytes.
    HexEncodedBytes hex_encoded_bytes;
    HexToBytes(hex, hex_encoded_bytes.data);
    return hex_encoded_bytes;
  }

  // This string_view is valid until the next call to ToEncodedDataView.
  std::string_view ToEncodedDataView() const {
    static thread_local std::string output;
    BytesToHex(data, output);
    return output;
  }

  static HexEncodedBytes FromSpan(ByteSpanConst in_data) {
    HexEncodedBytes bytes;
    bytes.data.assign(in_data.begin(), in_data.end());
    return bytes;
  }

  operator ByteSpanConst() const {
    return data;
  }

  ByteSpanConst val() const {
    return data;
  }

  bool operator==(const HexEncodedBytes& other) const = default;
};

struct Base64EncodedBytes {
  std::vector<std::uint8_t> data;

  static Base64EncodedBytes FromEncodedData(std::string_view base64) {
    // Convert the base 64 to bytes.
    Base64EncodedBytes base64_encoded_bytes;
    DecodeBase64Data(base64, base64_encoded_bytes.data);

    // And return this
    return base64_encoded_bytes;
  }

  // This string_view is valid until the next call to ToEncodedDataView.
  std::string_view ToEncodedDataView() const {
    static thread_local std::string output;
    EncodeBase64Data(data, output);
    return output;
  }

  static Base64EncodedBytes FromSpan(ByteSpanConst in_data) {
    Base64EncodedBytes bytes;
    bytes.data.assign(in_data.begin(), in_data.end());
    return bytes;
  }

  operator ByteSpanConst() const {
    return data;
  }

  ByteSpanConst val() const {
    return data;
  }
};

// Wrapper that, when used with glaze, serialises to a string of hex encoded bytes.
//
// This is currently only necessary for key types in maps, otherwise using a std::array (or alias
// like Address, Hash) is suitable. For more information see the comment on the `operator
// std::string_view() const` method.
template <typename T>
  requires traits::IsArray<T>::value
struct FixedData {
  T value;

  FixedData() {}
  FixedData(T value) : value{value} {}

  operator T&() {
    return value;
  }

  const T& val() const {
    return value;
  }

  T& val() {
    return value;
  }

  auto operator<(auto& other) const {
    return value < other.value;
  }

  static Result<void> FromEncodedData(FixedData<T>& hex_value, std::string_view hex_string) {
    // Check its size.
    if (hex_string.size() != 2 + 2 * hex_value.value.size()) {
      return ResultError();
    }

    // Convert the hex to bytes.
    static thread_local std::vector<std::uint8_t> data;
    somnia::HexToBytes(hex_string, data);
    if (data.size() != sizeof(hex_value.value)) {
      // Resize to the correct size.
      data.resize(sizeof(hex_value.value));
    }

    // Copy into the value.
    memcpy(&hex_value.value, data.data(), sizeof(hex_value.value));

    return ResultOk();
  }

  static Result<T> FromEncodedData(std::string_view hex) {
    FixedData value;
    TRY(FromEncodedData(value, hex));
    return ResultOk(value.value);
  }

  // This string_view is valid until the next call to ToEncodedDataView.
  std::string_view ToEncodedDataView() const {
    static thread_local std::string output;
    BytesToHex(value, output);
    return output;
  }

  // Glaze has slightly weird behaviour with serialising/deserialising maps. As a JSON object can
  // only have string keys, glaze automatically adds quoted_t around whatever type you use for the
  // key, which means if you have a custom type that serialises to a string it will get two sets of
  // quotes (i.e. "\"value\"" instead of "value"). However, it doesn't do this for types which
  // satisfy the `glz::detail::str_t` type trait (e.g. std::string). So adding this method to our
  // custom type gives it the `str_t` type trait, which means it won't get double quoted. More
  // discussion here https://github.com/stephenberry/glaze/issues/1477
  // TODO: update blaze so we can make this explicit (after stephenberry/glaze#1483)
  operator std::string_view() const {
    return ToEncodedDataView();
  }
};

// Glaze does support variants, but it only supports deserialising them if it considers the types
// uniquely deducible. This isn't always the case for ETH JSON types, so we support a wrapper that
// will first try and decode as a deducible std::variant, and if that fails, try each element in
// turn until it has a successful decode.
template <typename... Elements>
struct JSONVariant {
  std::variant<Elements...> value;

  template <typename... Args>
  JSONVariant(Args&&... args) : value{std::forward<Args>(args)...} {}

  bool operator==(const JSONVariant&) const = default;
};

}  // namespace json
}  // namespace somnia