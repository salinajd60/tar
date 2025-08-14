#pragma once

#include "somnia/lib/common_basic.h"
#include <cstddef>
#include <cstring>
#include <vector>

namespace somnia {

// `output` must have size 2 + data.size() * 2. The 0x will be appended.
void EncodeHexData(Span<const std::uint8_t> data, Span<char> output);
// `output` must have size `data.size() / 2`, and must have the 0x stripped.
void DecodeHexData(Span<const char> data, Span<std::uint8_t> output);

template <typename T>
inline std::enable_if_t<std::is_integral_v<T>, std::string> IntegralToHex(T value) {
  std::string output;
  output.resize(2 + sizeof(T) * 2);
  T swapped_endian_value;
  for (int i = 0; i < sizeof(T); i++) {
    memcpy((void*)(reinterpret_cast<const std::uint8_t*>(&swapped_endian_value) + i),
           (void*)(reinterpret_cast<const std::uint8_t*>(&value) + sizeof(T) - 1 - i), 1);
  }
  EncodeHexData(
      ByteSpanConst(reinterpret_cast<const std::uint8_t*>(&swapped_endian_value), sizeof(T)),
      output);
  return output;
}

inline void BytesToHex(Span<const std::uint8_t> data, std::string& output) {
  output.resize(2 + data.size() * 2);
  EncodeHexData(data, output);
}

inline std::string BytesToHex(Span<const std::uint8_t> data) {
  std::string output;
  output.resize(2 + data.size() * 2);
  EncodeHexData(data, output);
  return output;
}

inline std::string BytesToHexNoPrefix(Span<const std::uint8_t> data) {
  std::string output = BytesToHex(data);
  output.erase(0, 2);
  return output;
}

inline std::string BytesToHex(std::string_view data) {
  return BytesToHex(ByteSpanConst(reinterpret_cast<const std::uint8_t*>(data.data()), data.size()));
}

inline std::string BytesToString(Span<const std::uint8_t> data) {
  return std::string(reinterpret_cast<const char*>(data.data()), data.size());
}

template <typename T>
std::string StaticTypeToHex(const T& value) {
  static_assert(std::is_trivially_copyable_v<T>);
  return BytesToHex({reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)});
}

// The string_view is valid until the next vall to this function on this thread.
template <typename T>
inline std::string_view StaticTypeToHexView(const T& value) {
  // Statically allocate hex data.
  static thread_local std::array<char, 2 + 2 * sizeof(T)> hex_data;

  // And encode the hex data.
  EncodeHexData({reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}, hex_data);

  return std::string_view(&hex_data[0], hex_data.size());
}

inline void HexToBytes(std::string_view hex, std::vector<std::uint8_t>& bytes) {
  DEBUG_ASSERT(hex.size() % 2 == 0);

  // Strip the 0x.
  if (hex.rfind("0x", 0) == 0) {
    hex = hex.substr(2);
  }

  // Find the number of bytes needed.
  std::size_t num_bytes = hex.size() / 2;
  bytes.resize(num_bytes);

  // And decode the full bytes.
  DecodeHexData({hex.data(), num_bytes * 2}, bytes);
}

inline std::vector<std::uint8_t> HexToBytes(std::string_view hex) {
  std::vector<std::uint8_t> bytes;
  HexToBytes(hex, bytes);
  return bytes;
}

template <typename T>
static inline T HexToArray(const std::string_view& hex) {
  T data;
  static thread_local std::vector<std::uint8_t> bytes;
  HexToBytes(hex, bytes);
  RELEASE_ASSERT(bytes.size() == data.size());
  memcpy(&data[0], &bytes[0], data.size());
  return data;
}

// This converts a hex string to an array, but if the hex string is shorter than the array, the
// front of the hex string is filled with zeros.
template <typename T>
static inline T HexToArrayWithStrippedLeadingZeros(std::string_view hex) {
  // Strip the 0x.
  if (hex.rfind("0x", 0) == 0) {
    hex = hex.substr(2);
  }

  // Copy the hex string into the end of hex_data, which is filled with zeros.
  std::array<char, sizeof(T) * 2> hex_data;
  hex_data.fill('0');
  std::size_t bytes_to_copy = std::min<std::size_t>(hex.length(), hex_data.size());
  memcpy(hex_data.data() + hex_data.size() - bytes_to_copy, hex.data(), bytes_to_copy);

  // Then convert the hex to the value.
  T value;
  DecodeHexData(hex_data, ByteSpan(reinterpret_cast<std::uint8_t*>(&value), sizeof(value)));

  return value;
}

// Removes leading zeroes from the provided hex string
//
// e.g. "0x000123" -> "0x123"
void TrimHexString(const std::string_view& hex, std::string& output);
std::string TrimHexString(const std::string_view& hex);

}  // namespace somnia