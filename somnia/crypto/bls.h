#pragma once

#include "somnia/crypto/ecdsa.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/keccak.h"
#include "somnia/smash/smash.h"

#include <random>

namespace somnia {

namespace bls {

using PublicKey = std::array<std::uint8_t, 96>;
using CompressedPublicKey = std::array<std::uint8_t, 48>;
using PrivateKey = std::array<std::uint8_t, 32>;
// This is an ECDSA signature which links the ECDSA public key to the BLS public key.
using ProofOfAddress = ecdsa::Signature;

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

inline PublicKey ZeroPublicKey() {
  return PublicKey{};
}

inline ProofOfAddress CreateProofOfAddress(const PublicKey& bls_public_key,
                                           const ecdsa::PrivateKey& ecdsa_private_key) {
  Hash message = smash::HashMessage<"proof_of_address">(bls_public_key);
  return ecdsa::CreateSignature(message, ecdsa_private_key);
}

inline bool VerifyProofOfAddress(const PublicKey& bls_public_key, const Address& account,
                                 const ProofOfAddress& proof_of_address) {
  Hash message = smash::HashMessage<"proof_of_address">(bls_public_key);
  return ecdsa::RecoverAddressFromSignature(message, proof_of_address) ==
      Optional<Address>{account};
}

PrivateKey GenerateRandomPrivateKey();
PrivateKey GenerateNonRandomPrivateKey(std::uint64_t seed);
PublicKey GetPublicKey(const PrivateKey& private_key);
Optional<CompressedPublicKey> CompressPublicKey(const PublicKey& public_key);
Optional<PublicKey> DecompressPublicKey(const CompressedPublicKey& public_key);

namespace non_pop {
using Signature = std::array<std::uint8_t, 192>;
using AggregateSignature = Signature;

Signature CreateSignature(const Hash& message_hash, const PrivateKey& private_key);
bool VerifySignature(const PublicKey& public_key, const Hash& message_hash,
                     const Signature& signature);

AggregateSignature
CreateAggregateSignatureOnDifferentMessages(const std::vector<Signature>& signatures);

bool VerifyAggregateSignatureOnDifferentMessages(const AggregateSignature& aggregate_signature,
                                                 const std::vector<Hash>& messages,
                                                 const std::vector<PublicKey>& public_keys);
}  // namespace non_pop

namespace pop {
// Partial and aggregate signatures using the Proof of Possession scheme require different
// signatures.
using Signature = std::array<std::uint8_t, 192>;
using ProofOfPossession = Signature;
using AggregateSignature = Signature;

// This is a BLS public key which has had it's proof of possession proved. It can only be created by
// `VerifyProofOfPossession`, and is required for pop batch verification.
struct ProofOfPossessedPublicKey {
  ProofOfPossessedPublicKey() : public_key{{}} {}

  static ProofOfPossessedPublicKey UnsafeUnvalidatedPublicKey(const PublicKey& public_key) {
    return ProofOfPossessedPublicKey{public_key};
  }

  bool operator==(const ProofOfPossessedPublicKey& other) const = default;

  auto CollectProperties() const {
    return smash::Properties(public_key);
  }

  const PublicKey& GetPublicKey() const {
    return public_key;
  }

private:
  PublicKey public_key;

  ProofOfPossessedPublicKey(const PublicKey& public_key) : public_key{public_key} {};
};

Signature CreateSignature(const Hash& message_hash, const PrivateKey& private_key);
bool VerifySignature(const PublicKey& public_key, const Hash& message_hash,
                     const Signature& signature);

// For a public key to be used in the proof of possession system, they must have had their
// public key verified with a proof of possession.
ProofOfPossession CreateProofOfPossession(const PrivateKey& private_key);
Optional<ProofOfPossessedPublicKey>
VerifyProofOfPossession(const PublicKey& public_key, const ProofOfPossession& proof_of_possession);
AggregateSignature CreateAggregateSignatureOnSameMessage(const std::vector<Signature>& signatures);

bool VerifyAggregateSignatureOnSameMessage(
    const AggregateSignature& aggregate_signature, Hash message_hash,
    const std::vector<ProofOfPossessedPublicKey>& public_keys);

}  // namespace pop
}  // namespace bls
}  // namespace somnia

template <>
struct std::hash<somnia::bls::HashablePublicKey> {
  auto operator()(const somnia::bls::HashablePublicKey& key) const {
    // Just use the lower 8 bytes of the address directly, as it is already a great hash.
    size_t result;
    memcpy(&result, &key.public_key, sizeof(size_t));
    return result;
  }
};

template <>
struct std::hash<somnia::bls::HashablePrivateKey> {
  auto operator()(const somnia::bls::HashablePrivateKey& key) const {
    // Just use the lower 8 bytes of the address directly, as it is already a great hash.
    size_t result;
    memcpy(&result, &key.private_key, sizeof(size_t));
    return result;
  }
};
