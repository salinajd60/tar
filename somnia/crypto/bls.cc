#include "somnia/crypto/bls.h"
#include "somnia/lib/metrics.h"
#include <bls.hpp>
#include <blst.h>

namespace somnia {

inline ThreadSafeCounterMetric<std::uint64_t> kBlsSignaturesCreated{
    "bls_metrics", {{"type", "signatures_created"}}};
inline ThreadSafeCounterMetric<std::uint64_t> kBlsSignaturesAggregated{
    "bls_metrics", {{"type", "signatures_aggregated"}}};
inline ThreadSafeCounterMetric<std::uint64_t> kBlsSignaturesIndividualVerified{
    "bls_metrics", {{"type", "individual_verified"}}};
inline ThreadSafeCounterMetric<std::uint64_t> kBlsSignaturesNonPopAggregateVerified{
    "bls_metrics", {{"type", "non_pop_aggregate_verified"}}};
inline ThreadSafeCounterMetric<std::uint64_t> kBlsSignaturesPopAggregateVerified{
    "bls_metrics", {{"type", "pop_aggregate_verified"}}};
inline ThreadSafeCounterMetric<std::uint64_t> kBlsSignaturesProofOfPossessionCreated{
    "bls_metrics", {{"type", "proof_of_poss_created"}}};
inline ThreadSafeCounterMetric<std::uint64_t> kBlsSignaturesProofOfPossessionVerified{
    "bls_metrics", {{"type", "proof_of_poss_verified"}}};

namespace bls {

using UncompressedPublicKey = std::array<std::uint8_t, 144>;

const std::string NON_POP_CIPHERSUITE_ID = "BLS_SIG_BLS12381G2_XMD:SHA-256_SSWU_RO_AUG_";
const std::string POP_CIPHERSUITE_ID = "BLS_SIG_BLS12381G2_XMD:SHA-256_SSWU_RO_POP_";
const std::string POP_POP_CIPHERSUITE_ID = "BLS_POP_BLS12381G2_XMD:SHA-256_SSWU_RO_POP_";

::bls::PrivateKey ToBLS(const PrivateKey& private_key) {
  return ::bls::PrivateKey::FromBytes({private_key.data(), private_key.size()});
}

PrivateKey FromBLS(const ::bls::PrivateKey& private_key) {
  PrivateKey output;
  private_key.Serialize(output.data());
  return output;
}

::bls::G1Element ToBLSG1(const PublicKey& public_key) {
  // Deserialise the public key.
  blst_p1_affine public_key_point;
  blst_p1_deserialize(&public_key_point, public_key.data());

  // Convert it to non affine.
  return ::bls::G1Element::FromAffine(public_key_point);
}

PublicKey FromBLSG1(const ::bls::G1Element& public_key) {
  blst_p1 point;
  public_key.ToNative(&point);

  PublicKey output;
  blst_p1_serialize(output.data(), &point);
  return output;
}

::bls::G2Element ToBLSG2(const std::array<std::uint8_t, 192>& signature) {
  // Deserialise the signature.
  blst_p2_affine signature_point;
  blst_p2_deserialize(&signature_point, signature.data());

  // Convert it to non affine.
  return ::bls::G2Element::FromAffine(signature_point);
}

std::array<std::uint8_t, 192> FromBLSG2(const ::bls::G2Element& signature) {
  blst_p2 point;
  signature.ToNative(&point);

  std::array<std::uint8_t, 192> output;
  blst_p2_serialize(output.data(), &point);
  return output;
}

PrivateKey GenerateRandomPrivateKey() {
  std::array<std::uint8_t, 32> seed;
  GenerateRandomBytes(seed);
  return FromBLS(::bls::AugSchemeMPL().KeyGen(seed));
}

PrivateKey GenerateNonRandomPrivateKey(std::uint64_t seed) {
  std::array<std::uint8_t, 32> seed_bytes;
  GenerateNonRandomBytes(seed, seed_bytes);
  return FromBLS(::bls::AugSchemeMPL().KeyGen(seed_bytes));
}

PublicKey GetPublicKey(const PrivateKey& private_key) {
  return FromBLSG1(ToBLS(private_key).GetG1Element());
}

Optional<CompressedPublicKey> CompressPublicKey(const PublicKey& public_key) {
  // Deserialise the public key.
  blst_p1_affine public_key_point;
  blst_p1_deserialize(&public_key_point, public_key.data());

  // Compress it.
  CompressedPublicKey output;
  blst_p1_affine_compress(output.data(), &public_key_point);
  return output;
}

Optional<PublicKey> DecompressPublicKey(const CompressedPublicKey& public_key) {
  // Decompress the public key.
  blst_p1_affine decompressed_key;
  BLST_ERROR result = blst_p1_uncompress(&decompressed_key, public_key.data());
  if (result != BLST_SUCCESS) {
    return std::nullopt;
  }

  PublicKey output;
  blst_p1_affine_serialize(output.data(), &decompressed_key);
  return output;
}

namespace non_pop {

Signature CreateSignature(const Hash& message_hash, const PrivateKey& private_key) {
  kBlsSignaturesCreated.Increment();
  return FromBLSG2(::bls::AugSchemeMPL().Sign(ToBLS(private_key), ::bls::Bytes(message_hash)));
}

bool VerifySignature(const PublicKey& public_key, const Hash& message_hash,
                     const Signature& signature) {
  kBlsSignaturesIndividualVerified.Increment();
  return ::bls::AugSchemeMPL().Verify(ToBLSG1(public_key), message_hash, ToBLSG2(signature));
}

AggregateSignature
CreateAggregateSignatureOnDifferentMessages(const std::vector<Signature>& signatures) {
  // Add all of the signatures together.
  ::bls::G2Element sum;
  for (const auto& signature : signatures) {
    const ::bls::G2Element& bls_signature = ToBLSG2(signature);
    sum += bls_signature;
  }

  kBlsSignaturesAggregated.Increment();
  return FromBLSG2(sum);
}

bool VerifyAggregateSignatureOnDifferentMessages(const AggregateSignature& aggregate_signature,
                                                 const std::vector<Hash>& messages,
                                                 const std::vector<PublicKey>& public_keys) {
  RELEASE_ASSERT(messages.size() == public_keys.size());

  std::vector<::bls::G1Element> bls_public_keys;
  bls_public_keys.reserve(public_keys.size());
  for (const auto& public_key : public_keys) {
    bls_public_keys.emplace_back(ToBLSG1(public_key));
  }
  std::vector<::bls::Bytes> bls_messages;
  bls_messages.reserve(messages.size());
  for (const auto& hash : messages) {
    bls_messages.emplace_back(hash);
  }

  kBlsSignaturesNonPopAggregateVerified.Increment();
  return ::bls::AugSchemeMPL().AggregateVerify(bls_public_keys, bls_messages,
                                               ToBLSG2(aggregate_signature));
}

}  // namespace non_pop

namespace pop {

Signature CreateSignature(const Hash& message_hash, const PrivateKey& private_key) {
  // Deserialise the private key.
  blst_scalar private_key_scalar;
  blst_scalar_from_bendian(&private_key_scalar, private_key.data());

  // Hash the message onto a G2 point.
  blst_p2 point_to_sign;
  blst_hash_to_g2(&point_to_sign, message_hash.data(), message_hash.size(),
                  reinterpret_cast<const std::uint8_t*>(POP_CIPHERSUITE_ID.c_str()),
                  POP_CIPHERSUITE_ID.length(), nullptr, 0);

  // And sign that point.
  blst_sign_pk_in_g1(&point_to_sign, &point_to_sign, &private_key_scalar);

  // Then serialise the signature.
  Signature signature;
  static_assert(sizeof(signature) == 192);
  blst_p2_serialize(signature.data(), &point_to_sign);

  kBlsSignaturesCreated.Increment();
  return signature;
}

bool VerifySignature(const PublicKey& public_key, const Hash& message_hash,
                     const Signature& signature) {
  // Deserialise the public key.
  blst_p1_affine public_key_point;
  BLST_ERROR result = blst_p1_deserialize(&public_key_point, public_key.data());
  if (result != BLST_SUCCESS) {
    return false;
  }

  // Deserialise the signature.
  blst_p2_affine deserialised_signature;
  static_assert(sizeof(signature) == 192);
  BLST_ERROR error = blst_p2_deserialize(&deserialised_signature, signature.data());
  if (error != BLST_SUCCESS) {
    return false;
  }

  // Verify the message.
  result = blst_core_verify_pk_in_g1(
      &public_key_point, &deserialised_signature, true, message_hash.data(), message_hash.size(),
      (const uint8_t*)POP_CIPHERSUITE_ID.c_str(), POP_CIPHERSUITE_ID.length());

  kBlsSignaturesIndividualVerified.Increment();
  return result == BLST_SUCCESS;
}

ProofOfPossession CreateProofOfPossession(const PrivateKey& private_key) {
  kBlsSignaturesProofOfPossessionCreated.Increment();
  return FromBLSG2(::bls::PopSchemeMPL().PopProve(ToBLS(private_key)));
}

Optional<ProofOfPossessedPublicKey>
VerifyProofOfPossession(const PublicKey& public_key, const ProofOfPossession& proof_of_possession) {
  kBlsSignaturesProofOfPossessionVerified.Increment();
  bool result = ::bls::PopSchemeMPL().PopVerify(ToBLSG1(public_key), ToBLSG2(proof_of_possession));
  if (!result) {
    return std::nullopt;
  } else {
    return ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(public_key);
  }
}

AggregateSignature CreateAggregateSignatureOnSameMessage(const std::vector<Signature>& signatures) {
  // Add all of the signatures together.
  blst_p2 sum;
  memset(&sum, 0x00, sizeof(blst_p2));
  for (const auto& serialised_signature : signatures) {
    // Deserialise the signature.
    blst_p2_affine deserialised_signature;
    static_assert(sizeof(serialised_signature) == 192);
    BLST_ERROR result = blst_p2_deserialize(&deserialised_signature, serialised_signature.data());
    if (result != BLST_SUCCESS) {
      // This was an invalid signature.
      return {};
    }

    // Add the deserialised signature.
    blst_p2_add_or_double_affine(&sum, &sum, &deserialised_signature);
  }

  // And serialise the result.
  AggregateSignature output;
  blst_p2_serialize(output.data(), &sum);

  kBlsSignaturesAggregated.Increment();
  return output;
}

bool VerifyAggregateSignatureOnSameMessage(
    const AggregateSignature& aggregate_signature, Hash message_hash,
    const std::vector<ProofOfPossessedPublicKey>& public_keys) {
  // Add all of the public keys together.
  blst_p1 sum;
  memset(&sum, 0x00, sizeof(blst_p1));
  for (const auto& key : public_keys) {
    // Deserialise the public key.
    blst_p1_affine decompressed_key;
    BLST_ERROR result = blst_p1_deserialize(&decompressed_key, key.GetPublicKey().data());
    if (result != BLST_SUCCESS) {
      return false;
    }

    // Add it to the sum.
    blst_p1_add_or_double_affine(&sum, &sum, &decompressed_key);
  }

  // Deserialise the signature.
  blst_p2_affine sig_affine;
  static_assert(sizeof(aggregate_signature) == 192);
  BLST_ERROR error = blst_p2_deserialize(&sig_affine, aggregate_signature.data());
  if (error != BLST_SUCCESS) {
    return false;
  }

  // Convert the public key to its affine point.
  blst_p1_affine pubkey_affine;
  blst_p1_to_affine(&pubkey_affine, &sum);

  // Then verify the signature.
  auto result = blst_core_verify_pk_in_g1(&pubkey_affine, &sig_affine, true, /*hash*/
                                          message_hash.data(), message_hash.size(),
                                          (const uint8_t*)POP_CIPHERSUITE_ID.c_str(),
                                          POP_CIPHERSUITE_ID.length());

  kBlsSignaturesPopAggregateVerified.Increment();
  return result == BLST_SUCCESS;
}
}  // namespace pop

}  // namespace bls
}  // namespace somnia
