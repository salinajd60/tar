#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/smash/smash.h"

namespace somnia {

// This is a signature from a single replica, which can be gathered into a quorum signature.
struct PartialSignature {
  Address signer;
  bls::pop::Signature signature;

  auto CollectProperties() const {
    return smash::Properties(signer, signature);
  }

  static PartialSignature CreatePartialSignature(const Hash& message_hash,
                                                 const crypto::PrivateKeys& private_keys) {
    PartialSignature signature;
    signature.signer = private_keys.GetAddress();
    signature.signature = bls::pop::CreateSignature(message_hash, private_keys.GetBLSPrivateKey());
    return signature;
  }
};

// This contains a BLS aggregate signature, from a subset of the peers in a particular validator
// set. This subset is required to be larger than 2/3rds of the validator set.
struct QuorumSignature {
  bls::pop::AggregateSignature signature;
  Bitset participants;

  static QuorumSignature
  CreateQuorumSignature(const EpochData& epoch_data,
                        const std::vector<PartialSignature>& partial_signatures);
  // This will batch verify all signatures together, and then filter the signatures if any of them
  // are invalid.
  static Optional<QuorumSignature> CreateQuorumSignatureFromUnvalidatedSignatures(
      const EpochData& epoch_data, const Hash& message_hash,
      const std::vector<PartialSignature>& partial_signatures,
      std::vector<Address>& invalid_signatures);
  bool Verify(const EpochData& epoch_data, const Hash& message_hash,
              std::uint64_t voting_share_required = kTwoFPlusOneVotes) const;

  bool operator==(const QuorumSignature& other) const {
    return signature == other.signature && participants == other.participants;
  }

  bool operator!=(const QuorumSignature& other) const {
    return !(*this == other);
  }

  auto CollectProperties() const {
    return smash::Properties(signature, participants);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "QuorumSignature(signature: {}, participants: {})", signature,
                          participants);
  }
};

}  // namespace somnia