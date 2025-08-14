#pragma once

#include "somnia/data_chains/data_chain.h"
#include "somnia/epoch/certificate.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/smash/smash.h"
#include <cstdint>

namespace somnia {

// This advances a particular data chain to a new tip. This requires quorum of two thirds of
// peers, to prove the network has all agreed on the new data chain tips.
struct AdvanceDataChainTransaction {
  // This is the head commitment for what this data chain is being advanced to.
  DataChain::HeadCommitment head_commitment;

  // This signs this full message from a set of peers. Peers will only sign this message if they
  // locally have the data chain up to this tip.
  QuorumSignature quorum_signature;

  auto CollectProperties() const {
    return smash::Properties(head_commitment, quorum_signature);
  }

  bool Verify(const EpochData& epoch_data) const {
    if (epoch_data.epoch_number != head_commitment.data_chain_id.data_chain_epoch_number) {
      // This data chain is not in this epoch.
      return false;
    }

    return quorum_signature.Verify(epoch_data, head_commitment.GetMessageHash());
  }

  bool operator==(const AdvanceDataChainTransaction& other) const {
    return head_commitment == other.head_commitment && quorum_signature == other.quorum_signature;
  }
};
}  // namespace somnia
