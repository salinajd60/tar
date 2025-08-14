#include "somnia/crypto/ecdsa.h"
#include "somnia/lib/metrics.h"
#include <openssl/rand.h>
#include <secp256k1.h>
#include <secp256k1_recovery.h>
#include <random>

namespace somnia {

inline ThreadSafeCounterMetric<std::uint64_t> kECDSASignaturesCreated{"ecdsa_metrics",
                                                                      {{"type", "created"}}};
inline ThreadSafeCounterMetric<std::uint64_t> kECDSASignaturesVerified{"ecdsa_metrics",
                                                                       {{"type", "verified"}}};

namespace ecdsa {

inline secp256k1_context* GetContext() {
  static secp256k1_context* context = []() {
    auto* ctx = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
    std::array<std::uint8_t, 32> random_seed;
    GenerateRandomBytes(random_seed);
    int result = secp256k1_context_randomize(ctx, random_seed.data());
    RELEASE_ASSERT(result);
    return ctx;
  }();
  return context;
}

PrivateKey GenerateRandomPrivateKey() {
  PrivateKey private_key;
  while (true) {
    GenerateRandomBytes({reinterpret_cast<std::uint8_t*>(&private_key), sizeof(PrivateKey)});
    // We loop until we have a valid private key, as it can be outside of the range with a
    // negligible probability.
    if (secp256k1_ec_seckey_verify(GetContext(), private_key.data())) {
      break;
    }
  }
  return private_key;
}

PrivateKey GenerateNonRandomPrivateKey(std::uint64_t seed) {
  PrivateKey private_key;
  std::uniform_int_distribution<uint64_t> distribution;
  std::mt19937_64 generator(seed);
  while (true) {
    GenerateNonRandomBytes(distribution(generator),
                           {reinterpret_cast<std::uint8_t*>(&private_key), sizeof(PrivateKey)});
    // We loop until we have a valid private key, as it can be outside of the range with a
    // negligible probability.
    if (secp256k1_ec_seckey_verify(GetContext(), private_key.data())) {
      break;
    }
  }
  return private_key;
}

PublicKey GetPublicKey(const PrivateKey& private_key) {
  // Create the public key.
  secp256k1_pubkey deserialised_public_key;
  if (!secp256k1_ec_pubkey_create(GetContext(), &deserialised_public_key,
                                  reinterpret_cast<const std::uint8_t*>(&private_key))) {
    RELEASE_ASSERT(false && "invalid secp256k1 private key");
  }

  // Serialise the public key.
  PublicKey public_key;
  static_assert(sizeof(public_key) == 33);
  std::size_t output_size = public_key.size();
  (void)secp256k1_ec_pubkey_serialize(GetContext(), public_key.data(), &output_size,
                                      &deserialised_public_key, SECP256K1_EC_COMPRESSED);
  RELEASE_ASSERT(output_size == public_key.size());
  return public_key;
}

Optional<UncompressedPublicKey> DecompressPublicKey(const PublicKey& public_key) {
  // Parse the compressed public key.
  secp256k1_pubkey uncompressed_public_key;
  if (!secp256k1_ec_pubkey_parse(GetContext(), &uncompressed_public_key, public_key.data(),
                                 public_key.size())) {
    return std::nullopt;
  }

  // Serialise into the uncompressed version.
  UncompressedPublicKey uncompressed_public_key_bytes;
  std::size_t output_size = uncompressed_public_key_bytes.size();
  (void)secp256k1_ec_pubkey_serialize(GetContext(), uncompressed_public_key_bytes.data(),
                                      &output_size, &uncompressed_public_key,
                                      SECP256K1_EC_UNCOMPRESSED);
  RELEASE_ASSERT(output_size == uncompressed_public_key_bytes.size());
  return uncompressed_public_key_bytes;
}

Optional<Address> AddressFromPublicKey(const PublicKey& public_key) {
  // Decompress the public key.
  Optional<UncompressedPublicKey> uncompressed_public_key = DecompressPublicKey(public_key);
  if (!uncompressed_public_key) {
    return std::nullopt;
  }

  // Hash the uncompressed public key without the first byte.
  Hash hash = Keccak256::HashData(
      ByteSpanConst(uncompressed_public_key->data() + 1, uncompressed_public_key->size() - 1));
  return AddressFromHash(hash);
}

Signature CreateSignature(const Hash& message_hash, const PrivateKey& private_key) {
  secp256k1_ecdsa_recoverable_signature uncompressed_signature;
  if (!secp256k1_ecdsa_sign_recoverable(GetContext(), &uncompressed_signature, message_hash.data(),
                                        private_key.data(), NULL, NULL)) {
    RELEASE_ASSERT(false && "signing failed");
  }

  // Serialise the signature.
  Signature signature;
  int recovery_id = 0;
  static_assert(sizeof(signature) == 65);
  if (!secp256k1_ecdsa_recoverable_signature_serialize_compact(
          GetContext(), signature.data(), &recovery_id, &uncompressed_signature)) {
    RELEASE_ASSERT(false && "failed to serialise signature");
  }
  RELEASE_ASSERT(recovery_id < 256);
  signature[64] = static_cast<std::uint8_t>(recovery_id);

  kECDSASignaturesCreated.Increment();
  return signature;
}

Optional<PublicKey> RecoverPublicKeyFromSignature(const Hash& message_hash,
                                                  const Signature& signature) {
  int recovery_id = static_cast<int>(signature[64]);
  if (recovery_id < 0 || recovery_id > 3) {
    return std::nullopt;
  }

  // Deserialise the signature.
  secp256k1_ecdsa_recoverable_signature uncompressed_signature;
  if (!secp256k1_ecdsa_recoverable_signature_parse_compact(GetContext(), &uncompressed_signature,
                                                           signature.data(), recovery_id)) {
    return std::nullopt;
  }

  // Recover the public key.
  secp256k1_pubkey uncompressed_public_key;
  if (!secp256k1_ecdsa_recover(GetContext(), &uncompressed_public_key, &uncompressed_signature,
                               message_hash.data())) {
    return std::nullopt;
  }

  // Serialise the public key.
  PublicKey public_key;
  static_assert(sizeof(public_key) == 33);
  std::size_t output_size = public_key.size();
  (void)secp256k1_ec_pubkey_serialize(GetContext(), public_key.data(), &output_size,
                                      &uncompressed_public_key, SECP256K1_EC_COMPRESSED);
  RELEASE_ASSERT(output_size == public_key.size());

  kECDSASignaturesVerified.Increment();
  return public_key;
}

Optional<Address> RecoverAddressFromSignature(const Hash& message_hash,
                                              const Signature& signature) {
  int recovery_id = static_cast<int>(signature[64]);
  if (recovery_id < 0 || recovery_id > 3) {
    return std::nullopt;
  }

  // Deserialise the signature.
  secp256k1_ecdsa_recoverable_signature uncompressed_signature;
  if (!secp256k1_ecdsa_recoverable_signature_parse_compact(GetContext(), &uncompressed_signature,
                                                           signature.data(), recovery_id)) {
    return std::nullopt;
  }

  // Recover the public key.
  secp256k1_pubkey uncompressed_public_key;
  if (!secp256k1_ecdsa_recover(GetContext(), &uncompressed_public_key, &uncompressed_signature,
                               message_hash.data())) {
    return std::nullopt;
  }

  // Serialise the public key.
  UncompressedPublicKey serialised_public_key;
  static_assert(sizeof(serialised_public_key) == 65);
  std::size_t output_size = serialised_public_key.size();
  (void)secp256k1_ec_pubkey_serialize(GetContext(), serialised_public_key.data(), &output_size,
                                      &uncompressed_public_key, SECP256K1_EC_UNCOMPRESSED);

  // Hash the uncompressed public key without the first byte.
  Hash hash = Keccak256::HashData(
      ByteSpanConst(serialised_public_key.data() + 1, serialised_public_key.size() - 1));
  kECDSASignaturesVerified.Increment();
  return AddressFromHash(hash);
}

bool VerifySignature(const PublicKey& public_key, const Hash& message_hash,
                     const Signature& signature) {
  return RecoverPublicKeyFromSignature(message_hash, signature) == Optional{public_key};
}

ecdsa::Signature BuildSignatureFromParts(bool v, uint256 r, uint256 s) {
  // Convert `r` and `s` into big-endian.
  r = SwapEndian(r);
  s = SwapEndian(s);

  // Then build the signature from there parts.
  ecdsa::Signature signature;
  static_assert(sizeof(signature) == 65);
  memcpy(signature.data(), &r, 32);
  memcpy(signature.data() + 32, &s, 32);
  signature[64] = static_cast<std::uint8_t>(v);
  return signature;
}

void BreakSignatureIntoParts(const ecdsa::Signature& signature, bool& v, uint256& r, uint256& s) {
  // Pull out the parts, which are big endian.
  memcpy(&r, signature.data(), 32);
  memcpy(&s, signature.data() + 32, 32);
  v = signature[64] != 0;

  // Then swap endian.
  r = SwapEndian(r);
  s = SwapEndian(s);
}

}  // namespace ecdsa
}  // namespace somnia
