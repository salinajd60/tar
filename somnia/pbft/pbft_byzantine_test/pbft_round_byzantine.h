#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_node_context.h"
#include "somnia/pbft/pbft_round_manager.h"
#include "somnia/pbft/pbft_types.h"

namespace somnia {
namespace pbft {
namespace byzantine_test {

// A PbftRoundManager that does not broadcast any message.
struct PbftRoundManagerSilent : public PbftRoundManager {
  struct TestParameters {};

  PbftRoundManagerSilent(PbftNodeContext& context, TestParameters test_parameters)
  : PbftRoundManager(context) {}
  virtual bool TryBroadcastPrePrepareMessage(PbftRound& round) override {
    return true;
  };
  virtual bool TryBroadcastPrepareMessage(PbftRound& round) override {
    return true;
  };
  virtual bool TryBroadcastCommitMessage(PbftRound& round) override {
    return true;
  };
};

// A PbftRoundManager with a custom private key.
struct PbftRoundManagerCustomKey : public PbftRoundManager {
  struct TestParameters {
    crypto::PrivateKeys private_key;
  };

  PbftRoundManagerCustomKey(PbftNodeContext& context, TestParameters test_parameters)
  : PbftRoundManager(context) {
    our_private_keys = std::move(test_parameters.private_key);
  }
};

// A PbftRoundManager that randomises its round messages.
struct PbftRoundManagerRandom : public PbftRoundManager {
  struct TestParameters {
    std::size_t seed = 0;
    bool only_randomise_pre_prepare = true;
  };

  PbftRoundManagerRandom(PbftNodeContext& context, TestParameters in_test_parameters)
  : PbftRoundManager(context)
  , test_parameters{std::move(in_test_parameters)}
  , generator{test_parameters.seed} {}

  virtual bool TryBroadcastPrePrepareMessage(PbftRound& round) override {
    if (our_private_keys.GetAddress() != epoch_data.ConsensusLeaderForView(round.view_number)) {
      // We are not currently the leader, so we should not propose anything.
      return false;
    }

    // Create a new request batch with a random ID.
    RequestBatchId random_request_batch_id = GenerateRandomRequestBatchId();
    RequestBatch new_request_batch;
    new_request_batch.network_descriptor = random_request_batch_id.network_descriptor;
    new_request_batch.sequence_number = random_request_batch_id.sequence_number;
    new_request_batch.timestamp = DurationToUnixMillis(current_time.time_since_epoch());
    new_request_batch.proposer_address = NonRandomAddress(test_parameters.seed);
    new_request_batch.request_payloads = GenerateRandomRequests();
    new_request_batch.sequence_commitment = NonRandomHash(test_parameters.seed);

    // And calculate the request batch hash.
    new_request_batch.request_batch_hash = new_request_batch.CalculateHash();

    // And broadcast a PrePrepareMessage containing the new request batch.
    PrePrepareMessage pre_prepare_message;
    pre_prepare_message.request_batch = new_request_batch;
    pre_prepare_message.view_number = random_request_batch_id.view_number;

    pre_prepare_message.signature = ecdsa::CreateSignature(pre_prepare_message.GetMessageHash(),
                                                           our_private_keys.GetECDSAPrivateKey());

    // And broadcast this new message to all peers.
    message_sender.SendMessageToAllPeers(pre_prepare_message);

    return true;
  };

  virtual bool TryBroadcastPrepareMessage(PbftRound& round) override {
    PrepareMessage prepare_message;

    if (test_parameters.only_randomise_pre_prepare) {
      if (!CanSendPrepareMessage(round)) {
        // This round either failed validation, or we do not have sufficient data to validate it
        // just yet. We must not sign a prepare message this round.
        return false;
      }

      // Broadcast a prepare agreeing with the batch.
      prepare_message.request_batch_id = *round.GetRequestBatchId();
      prepare_message.signature = PartialSignature::CreatePartialSignature(
          prepare_message.GetMessageHash(), our_private_keys);
    } else {
      // Broadcast a random prepare message.
      prepare_message.request_batch_id = GenerateRandomRequestBatchId();
      prepare_message.signature = PartialSignature::CreatePartialSignature(
          prepare_message.GetMessageHash(), our_private_keys);
    }

    // Broadcast the prepare message to all peers.
    message_sender.SendMessageToAllPeers(prepare_message);
    return true;
  };

  virtual bool TryBroadcastCommitMessage(PbftRound& round) override {
    CommitMessage commit_message;
    if (test_parameters.only_randomise_pre_prepare) {
      if (!CanSendCommitMessage(round)) {
        // This round either failed validation, or we do not have sufficient data to commit to it
        // just yet. We must not sign a commit message this round.
        return false;
      }

      // Broadcast a commit agreeing with the batch.
      commit_message.request_batch_id = *round.GetRequestBatchId();
      commit_message.signature = PartialSignature::CreatePartialSignature(
          commit_message.GetMessageHash(), our_private_keys);
    } else {
      // Broadcast a random commit message.
      commit_message.request_batch_id = GenerateRandomRequestBatchId();
      commit_message.signature = PartialSignature::CreatePartialSignature(
          commit_message.GetMessageHash(), our_private_keys);
    }

    // Broadcast the prepare message to all peers.
    message_sender.SendMessageToAllPeers(commit_message);

    return true;
  }

private:
  RequestBatchId GenerateRandomRequestBatchId() {
    RequestBatchId request_batch_id;
    request_batch_id.network_descriptor = {RandomInteger<std::uint64_t>(0, 256, generator),
                                           NonRandomHash(test_parameters.seed)};
    request_batch_id.view_number = RandomInteger<ViewNumber>(0, 256, generator);
    request_batch_id.sequence_number = RandomInteger<SequenceNumber>(0, 256, generator);
    request_batch_id.request_batch_hash = NonRandomHash(test_parameters.seed);
    return request_batch_id;
  }

  std::vector<RequestPayload> GenerateRandomRequests(std::size_t n = 32) {
    std::vector<RequestPayload> requests;
    for (std::size_t i = 0; i < n; i++) {
      RequestPayload& request = requests.emplace_back();
      request.data.resize(RandomInteger(0, 2048, generator));
      GenerateNonRandomBytes(test_parameters.seed, request.data);
      request.payload_hash = request.CalculatePayloadHash();
    }
    return requests;
  }

  TestParameters test_parameters;
  std::mt19937_64 generator;
};

// A PbftRoundManager that broadcasts conflicting pre-prepare messages to the validators.
struct PbftRoundManagerConflictingPrePrepare : public PbftRoundManager {
  struct TestParameters {};

  PbftRoundManagerConflictingPrePrepare(PbftNodeContext& context, TestParameters test_parameters)
  : PbftRoundManager(context) {}

  virtual bool TryBroadcastPrePrepareMessage(PbftRound& round) override {
    if (our_private_keys.GetAddress() != epoch_data.ConsensusLeaderForView(round.view_number)) {
      // We are not currently the leader, so we should not propose anything.
      return false;
    }

    // Find any requests that we should propose (from the application layer).
    std::vector<RequestPayload> requests_to_propose =
        interface.GetRequestsToProposeFromProposalPool(network_setup.network_descriptor,
                                                       round.sequence_number);

    if (requests_to_propose.empty()) {
      return false;
    }

    // Add the sequence commitment, which we must have as `CanSendPrePrepareMessage` is true.
    Optional<Hash> commitment =
        interface.GetSequenceCommitment(network_setup.network_descriptor, round.sequence_number);
    RELEASE_ASSERT(commitment.has_value() &&
                   "Sequence commitment should exist, checked by "
                   "PbftRoundManager::CanSendPrePrepareMessage.");

    for (const auto& payload : requests_to_propose) {
      DEBUG_ASSERT(interface.ValidateRequest(network_setup.network_descriptor, payload));
      ALLOW_UNUSED(payload);
    }

    auto create_preprepare_with_requests =
        [&](const Span<RequestPayload> requests) -> PrePrepareMessage {
      // Create a new request batch for the sequence number of the round.
      RequestBatch request_batch;
      request_batch.network_descriptor = network_setup.network_descriptor;
      request_batch.sequence_number = round.sequence_number;
      request_batch.timestamp = DurationToUnixMillis(current_time.time_since_epoch());
      request_batch.proposer_address = our_private_keys.GetAddress();
      request_batch.request_payloads = {requests.begin(), requests.end()};
      request_batch.sequence_commitment = *commitment;

      // And calculate the request batch hash.
      request_batch.request_batch_hash = request_batch.CalculateHash();

      // And broadcast a PrePrepareMessage containing the new request batch.
      PrePrepareMessage pre_prepare_message;
      pre_prepare_message.request_batch = request_batch;
      pre_prepare_message.view_number = round.view_number;
      pre_prepare_message.signature = ecdsa::CreateSignature(pre_prepare_message.GetMessageHash(),
                                                             our_private_keys.GetECDSAPrivateKey());

      return pre_prepare_message;
    };

    // Create two different pre-prepare messages from the requests.
    PrePrepareMessage message_1 = create_preprepare_with_requests(
        {requests_to_propose.begin(), requests_to_propose.size() / 2});
    PrePrepareMessage message_2 = create_preprepare_with_requests(
        {requests_to_propose.begin() + requests_to_propose.size() / 2, requests_to_propose.end()});

    // And send conflicting pre-prepare messages to each half of the validators.
    std::size_t num_validators = epoch_data.validators.size();
    for (auto i = 0; i < num_validators; i++) {
      if (i < num_validators / 2) {
        message_sender.SendMessageToPeer(epoch_data.validators[i].address, message_1);
      } else {
        message_sender.SendMessageToPeer(epoch_data.validators[i].address, message_2);
      }
    }

    return true;
  }
};

// A PbftRoundManager which generates its own pre-prepare messages, then broadcasts a number of
// prepare and commit messages with many different private keys agreeing only to its own proposals.
struct PbftRoundManagerWithManyKeysSelfAgreeing : public PbftRoundManager {
  struct TestParameters {
    std::vector<crypto::PrivateKeys> custom_keys_parameters;
  };

  PbftRoundManagerWithManyKeysSelfAgreeing(PbftNodeContext& context, TestParameters test_parameters)
  : PbftRoundManager(context) {
    private_keys_list = test_parameters.custom_keys_parameters;
  }

  virtual bool TryBroadcastPrePrepareMessage(PbftRound& round) override {
    if (!CanSendPrePrepareMessage(round)) {
      // We may not have enough data to propose on this sequence number yet.
      return false;
    }

    // Fill the current round with a request batch to propose.
    FillRequestBatchForRound(round);

    // The round request batch must now filled.
    RELEASE_ASSERT(round.request_batch);

    // Broadcast a PrePrepareMessage containing our request batch.
    PrePrepareMessage pre_prepare_message;
    pre_prepare_message.request_batch = *round.request_batch;
    pre_prepare_message.view_number = round.view_number;
    pre_prepare_message.signature = ecdsa::CreateSignature(pre_prepare_message.GetMessageHash(),
                                                           our_private_keys.GetECDSAPrivateKey());

    // Broadcast this new message to all peers.
    message_sender.SendMessageToAllPeers(pre_prepare_message);

    // And remember we proposed this.
    request_batches_we_proposed.emplace(round.request_batch->request_batch_hash);

    return true;
  };

  virtual void ReceivedPrePrepareMessage(PrePrepareMessage message) override {
    if (!request_batches_we_proposed.contains(message.request_batch.request_batch_hash)) {
      // This pre-prepare message is not for a batch we propose, ignore it.
      return;
    }

    // Store the preprepared request batch.
    PbftRound& round_data = GetRound(message.view_number, message.request_batch.sequence_number);
    round_data.request_batch = std::move(message.request_batch);

    // And immediately broadcast a prepare for the round.
    TryBroadcastPrepareMessage(round_data);
  }

  virtual bool TryBroadcastPrepareMessage(PbftRound& round) override {
    if (!round.request_batch) {
      // We have not received the pre-prepared request batch for this round yet.
      return false;
    }

    // Broadcast a prepare agreeing with the batch with each of our private keys.
    for (const auto& key : private_keys_list) {
      PrepareMessage prepare_message;
      prepare_message.request_batch_id = *round.GetRequestBatchId();
      prepare_message.signature =
          PartialSignature::CreatePartialSignature(prepare_message.GetMessageHash(), key);
      message_sender.SendMessageToAllPeers(prepare_message);
    }

    return true;
  };

  virtual void ReceivedPrepareMessage(PrepareMessage message) override {
    if (!request_batches_we_proposed.contains(message.request_batch_id.request_batch_hash)) {
      // This prepare message is not for a batch we propose, ignore it.
      return;
    }

    // Retrieve the round data.
    PbftRound& round_data =
        GetRound(message.request_batch_id.view_number, message.request_batch_id.sequence_number);

    // And immediately broadcast a commit for the round.
    TryBroadcastCommitMessage(round_data);
  }

  virtual bool TryBroadcastCommitMessage(PbftRound& round) override {
    if (!round.request_batch) {
      // We have not received the request batch for this round yet.
      return false;
    }

    // And broadcast a commit message with each of our private keys.
    for (const auto& key : private_keys_list) {
      CommitMessage commit_message;
      commit_message.request_batch_id = *round.GetRequestBatchId();
      commit_message.signature =
          PartialSignature::CreatePartialSignature(commit_message.GetMessageHash(), key);

      // Broadcast this message to all peers.
      message_sender.SendMessageToAllPeers(commit_message);
    }

    return true;
  }

private:
  UnorderedSet<HashableHash> request_batches_we_proposed;
  std::vector<crypto::PrivateKeys> private_keys_list;
};

}  // namespace byzantine_test
}  // namespace pbft
}  // namespace somnia
