#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_node_context.h"
#include "somnia/pbft/pbft_request_sender.h"
#include "somnia/pbft/pbft_types.h"

namespace somnia {
namespace pbft {
namespace byzantine_test {

// A PbftRequestSender that does not broadcast any request messages.
struct PbftRequestSenderSilent : public PbftRequestSender {
  struct TestParameters {};

  PbftRequestSenderSilent(PbftNodeContext& context, TestParameters test_parameters)
  : PbftRequestSender(context) {}
  virtual void TryBroadcastRequestMessage(PendingSentRequest& request) override {
    return;
  };
};

// A PbftRequestSender with a custom private key.
struct PbftRequestSenderCustomKey : public PbftRequestSender {
  struct TestParameters {
    crypto::PrivateKeys private_key;
  };

  PbftRequestSenderCustomKey(PbftNodeContext& context, TestParameters test_parameters)
  : PbftRequestSender(context) {
    our_private_keys = std::move(test_parameters.private_key);
  }
};

}  // namespace byzantine_test
}  // namespace pbft
}  // namespace somnia
