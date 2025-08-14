#pragma once

#include "somnia/lib/blake.h"
#include "somnia/lib/common.h"
#include "somnia/lib/keccak.h"
#include "somnia/lib/rlp.h"
#include <algorithm>
#include <climits>
#include <functional>
#include <limits>
#include <random>
#include <vector>

namespace somnia {

inline std::ostream& operator<<(std::ostream& os, Address value) {
  os << BytesToHex(value);
  return os;
}

struct HashableAddress {
  Address address;

  HashableAddress() : address{Address{}} {}
  HashableAddress(Address v) : address{v} {}

  bool operator==(const HashableAddress& other) const {
    return address == other.address;
  }
};

inline Address RandomAddress() {
  Address value;
  GenerateRandomBytes({reinterpret_cast<std::uint8_t*>(&value), sizeof(value)});
  return value;
}

inline Address NonRandomAddress(std::uint64_t seed) {
  Address address;
  GenerateNonRandomBytes(seed, address);
  return address;
}

inline Address AddressFromHash(const Hash& hash) {
  Address address;
  memcpy(&address, reinterpret_cast<const std::uint8_t*>(&hash) + 12, 20);
  return address;
}

inline Hash AddressToHash(const Address& address) {
  Hash value = {};
  memcpy(reinterpret_cast<std::uint8_t*>(&value) + 12, &address[0], 20);
  return value;
}

inline uint256 AddressToUint256(const Address& address) {
  uint256 value = 0;
  memcpy(reinterpret_cast<std::uint8_t*>(&value) + 12, &address[0], 20);

  // Swap the endian.
  value = SwapEndian(value);

  return value;
}

inline constexpr Address AddressFromInt(std::uint64_t integer) {
  Address address{};
  for (std::size_t i = 0; i < 8; i++) {
    address[sizeof(Address) - 1 - i] = (integer >> (8 * i)) & 0xFF;
  }
  return address;
}

consteval Address ZeroAddress() {
  return Address{};
}

inline constexpr Address MaxAddress() {
  Address address{};
  address.fill(std::numeric_limits<std::uint8_t>::max());
  return address;
}

inline std::string AddressToHexString(Address address) {
  std::stringstream stream;
  stream << address;
  return stream.str();
}

inline Address HexStringToAddress(const std::string_view& hex) {
  return HexToArray<Address>(hex);
}

// Tests address equality when they are not likely to be equal.
inline bool AddressEqualsUnlikely(const Address& a, const Address& b) {
  std::uint64_t a_part;
  memcpy(&a_part, &a, 8);

  std::uint64_t b_part;
  memcpy(&b_part, &b, 8);

  if (LIKELY(a_part != b_part)) {
    return false;
  } else {
    return std::equal(a.begin() + 8, a.end(), b.begin() + 8);
  }
}

inline Address CreateContractAddress(Address creator, std::uint64_t nonce) {
  static thread_local std::array<std::vector<std::uint8_t>, 2> storage;
  RLPValueView value;
  value.list.emplace_back(RLPValueView::FromStaticType(creator, storage[0]));
  value.list.emplace_back(RLPValueView::FromStaticNumber(nonce, storage[1]));

  static thread_local std::vector<std::uint8_t> encoded;
  RLPEncoder::Encode(value, encoded);
  Hash hash = Keccak256::HashData(encoded);
  return AddressFromHash(hash);
}

inline Address CreateContractAddressSalted(Address creator, uint256 salt, Hash init_code_hash) {
  std::array<std::uint8_t, 1 + 20 + 32 + 32> data;
  data[0] = 0xFF;
  memcpy(data.data() + 1, &creator, 20);
  salt = SwapEndian(salt);
  memcpy(data.data() + 1 + 20, &salt, 32);
  memcpy(data.data() + 1 + 20 + 32, &init_code_hash, 32);
  Hash hash = Keccak256::HashData(data);
  return AddressFromHash(hash);
}

}  // namespace somnia

template <>
struct std::hash<somnia::HashableAddress> {
  auto operator()(const somnia::HashableAddress& key) const {
    // Just use the lower 8 bytes of the address directly, as it is already a great hash.
    size_t result;
    memcpy(&result, &key.address, sizeof(size_t));
    return result;
  }
};