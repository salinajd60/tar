#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/background_task.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

namespace somnia {

namespace ecdsa {

using PublicKey = std::array<std::uint8_t, 33>;
using UncompressedPublicKey = std::array<std::uint8_t, 65>;
using PrivateKey = std::array<std::uint8_t, 32>;
using Signature = std::array<std::uint8_t, 65>;

struct HashablePublicKey {
  PublicKey public_key;

  HashablePublicKey(const PublicKey& v) : public_key{v} {}

  bool operator==(const HashablePublicKey& other) const {
    return public_key == other.public_key;
  }
};

struct HashablePrivateKey {
  PrivateKey private_key;

  HashablePrivateKey(const PrivateKey& v) : private_key{v} {}

  bool operator==(const HashablePrivateKey& other) const {
    return private_key == other.private_key;
  }
};

PrivateKey GenerateRandomPrivateKey();
PrivateKey GenerateNonRandomPrivateKey(std::uint64_t seed);
PublicKey GetPublicKey(const PrivateKey& private_key);
Optional<UncompressedPublicKey> DecompressPublicKey(const PublicKey& public_key);
Optional<Address> AddressFromPublicKey(const PublicKey& public_key);
Signature CreateSignature(const Hash& message_hash, const PrivateKey& private_key);
Optional<PublicKey> RecoverPublicKeyFromSignature(const Hash& message_hash,
                                                  const Signature& signature);
Optional<Address> RecoverAddressFromSignature(const Hash& message_hash, const Signature& signature);
bool VerifySignature(const PublicKey& public_key, const Hash& message_hash,
                     const Signature& signature);
// `r` and `s` should be given as little-endian integers.
ecdsa::Signature BuildSignatureFromParts(bool v, uint256 r, uint256 s);
void BreakSignatureIntoParts(const ecdsa::Signature& signature, bool& v, uint256& r, uint256& s);

}  // namespace ecdsa
}  // namespace somnia

template <>
struct std::hash<somnia::ecdsa::HashablePublicKey> {
  auto operator()(const somnia::ecdsa::HashablePublicKey& key) const {
    // Just use the lower 8 bytes of the address directly, as it is already a great hash.
    size_t result;
    memcpy(&result, &key.public_key, sizeof(size_t));
    return result;
  }
};

template <>
struct std::hash<somnia::ecdsa::HashablePrivateKey> {
  auto operator()(const somnia::ecdsa::HashablePrivateKey& key) const {
    // Just use the lower 8 bytes of the address directly, as it is already a great hash.
    size_t result;
    memcpy(&result, &key.private_key, sizeof(size_t));
    return result;
  }
};