#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_checkpoint_manager.h"
#include "somnia/pbft/pbft_node_context.h"
#include "somnia/pbft/pbft_types.h"

namespace somnia {
namespace pbft {
namespace byzantine_test {

// A PbftCheckpointManager that does not send any messages.
struct PbftCheckpointManagerSilent : public PbftCheckpointManager {
  struct TestParameters {};

  PbftCheckpointManagerSilent(PbftNodeContext& context, TestParameters test_parameters)
  : PbftCheckpointManager(context) {}
  virtual void TrySendCheckpointMessage(PbftPersistentState::CheckpointState& checkpoint) override {
  }
};

// A PbftCheckpointManager with a custom private key.
struct PbftCheckpointManagerCustomKey : public PbftCheckpointManager {
  struct TestParameters {
    crypto::PrivateKeys private_key;
  };

  PbftCheckpointManagerCustomKey(PbftNodeContext& context, TestParameters test_parameters)
  : PbftCheckpointManager(context) {
    our_private_keys = std::move(test_parameters.private_key);
  }
};

}  // namespace byzantine_test
}  // namespace pbft
}  // namespace somnia
