#include "somnia/epoch/certificate.h"
#include "somnia/epoch/epoch_manager.h"

namespace somnia {

QuorumSignature
QuorumSignature::CreateQuorumSignature(const EpochData& epoch_data,
                                       const std::vector<PartialSignature>& partial_signatures) {
  // Create the bitset of participants.
  Bitset participants_bitset{epoch_data.GetCommitteeSize()};
  for (const PartialSignature& signature : partial_signatures) {
    std::size_t replica_index = epoch_data.GetReplicaIndex(signature.signer);
    // All votes must be from unique accounts.
    RELEASE_ASSERT(!participants_bitset.IsSet(replica_index));
    participants_bitset.Set(replica_index, true);
  }
  DEBUG_ASSERT(participants_bitset.GetNumSetSlow() == partial_signatures.size());

  // Aggregate the signatures.
  std::vector<bls::pop::Signature> signatures;
  signatures.reserve(partial_signatures.size());
  for (const PartialSignature& signature : partial_signatures) {
    signatures.emplace_back(signature.signature);
  }
  bls::pop::Signature aggregated_signature =
      bls::pop::CreateAggregateSignatureOnSameMessage(signatures);

  // The signers' combined votes should exceed the voting threshold.
  MAYBE_UNUSED std::uint64_t sum_of_votes = 0;
  for (const PartialSignature& signature : partial_signatures) {
    sum_of_votes += epoch_data.GetNumVotes(signature.signer);
  }
  RELEASE_ASSERT(sum_of_votes >= kTwoFPlusOneVotes);

  return QuorumSignature{std::move(aggregated_signature), std::move(participants_bitset)};
}

Optional<QuorumSignature> QuorumSignature::CreateQuorumSignatureFromUnvalidatedSignatures(
    const EpochData& epoch_data, const Hash& message_hash,
    const std::vector<PartialSignature>& partial_signatures,
    std::vector<Address>& invalid_signatures) {
  invalid_signatures.clear();

  // First try and create a quorum signature from all of the signatures, assuming they are valid.
  QuorumSignature quorum_signature = CreateQuorumSignature(epoch_data, partial_signatures);

  // Then verify this signature. It will only be valid if all partial signatures are valid.
  std::vector<bls::pop::ProofOfPossessedPublicKey> public_keys;
  public_keys.reserve(partial_signatures.size());
  for (std::size_t i = 0; i < partial_signatures.size(); i++) {
    public_keys.emplace_back(
        epoch_data.GetValidator(partial_signatures[i].signer).proved_public_key);
  }

  if (bls::pop::VerifyAggregateSignatureOnSameMessage(quorum_signature.signature, message_hash,
                                                      public_keys)) {
    // This aggregate signature is valid, meaning all signatures are themselves valid.
    return quorum_signature;
  }

  // At least one of the signatures is invalid. Verify them all independently.
  for (std::size_t i = 0; i < partial_signatures.size(); i++) {
    if (!bls::pop::VerifySignature(public_keys[i].GetPublicKey(), message_hash,
                                   partial_signatures[i].signature)) {
      // This signature is invalid.
      invalid_signatures.emplace_back(partial_signatures[i].signer);
    }
  }

  return std::nullopt;
}

bool QuorumSignature::Verify(const EpochData& epoch_data, const Hash& message_hash,
                             std::uint64_t voting_share_required) const {
  if (participants.GetNumElements() != epoch_data.GetCommitteeSize()) {
    // Wrong number of participants.
    return false;
  }

  std::uint64_t sum_of_participant_votes = 0;
  participants.ForEachTrue([&](std::size_t replica_index) {
    sum_of_participant_votes += epoch_data.GetNumVotes(replica_index);
  });

  if (sum_of_participant_votes < voting_share_required) {
    // Verification requires the signatures of two-thirds of the participants' voting weight.
    return false;
  }

  // Collect the public keys.
  std::vector<bls::pop::ProofOfPossessedPublicKey> public_keys;
  public_keys.reserve(participants.GetNumElements());
  participants.ForEachTrue([&](std::size_t replica_index) {
    const auto& validator = epoch_data.GetValidator(replica_index);
    public_keys.emplace_back(validator.proved_public_key);
  });

  // And verify the signature.
  return bls::pop::VerifyAggregateSignatureOnSameMessage(signature, message_hash, public_keys);
}

}  // namespace somnia