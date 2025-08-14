#include "somnia/node/protocol_network.h"
#include "somnia/pbft/pbft_node.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"

using namespace somnia;
using namespace somnia::pbft;

// This is a fuzzer, which runs four PBFT nodes, sends a random number of requests, at random
// intervals, and then randomly drops messages. It also, for some runs at random, fully disconnects
// one of the nodes.
//
// It then asserts that each connected node eventually commits all requests.
struct PbftFuzzer {
  static constexpr PbftNetworkDescriptor kNetworkDescriptor = {100, ZeroHash()};

  // We run four nodes, meaning we can tolerate one of them failing.
  static constexpr std::size_t kNumNodes = 4;

  // When sequence number N is committed, we set the sequence commitment for N +
  // `kSequenceCommitmentGap`.
  static constexpr std::size_t kSequenceCommitmentGap = 10;

  // This is the application interface for the fuzzer. It keeps track of which requests were
  // committed, and keeps track of a single nonce for a "global" channel, a requirement of
  // `PbftInterface`.
  struct NodePbftInterface : PbftInterface {
    PbftFuzzer& fuzzer;
    std::mt19937& generator;
    bool incorrect_commitments = false;
    PbftNode& pbft_node;
    std::vector<RequestBatch> committed_request_batches;
    UnorderedSet<std::size_t> committed_request_integers;
    Address our_address;
    OrderedMap<Hash, RequestPayload> proposal_pool;
    UnorderedMap<SequenceNumber, Hash> local_sequence_commitments;
    OrderedMap<Address, std::vector<PbftMessage>> pending_sent_messages;
    OrderedMap<Address, std::vector<PbftMessage>> flushed_sent_messages;
    Optional<FinalisedNetworkReceipt> finalised_network_receipt;

    NodePbftInterface(PbftFuzzer& fuzzer, std::mt19937& generator, const Address& our_address,
                      PbftNode& pbft_node)
    : fuzzer{fuzzer}, generator{generator}, pbft_node{pbft_node}, our_address{our_address} {}

    virtual void RequestBatchCommitted(const RequestBatch& request_batch) override {
      for (const auto& payload : request_batch.request_payloads) {
        spdlog::info("{} RequestBatchCommitted seq {} txn hash {} payload hash {} int {}",
                     AddressToHexString(our_address), request_batch.sequence_number,
                     HashToShortHexString(request_batch.request_batch_hash),
                     HashToShortHexString(payload.CalculatePayloadHash()),
                     RequestDataToInteger(payload.data));
      }

      // Apply the sequence commitment for the future sequence number.
      Hash commitment = HashFromInt(request_batch.sequence_number + kSequenceCommitmentGap);
      if (incorrect_commitments) {
        GenerateNonRandomBytes(generator, commitment);
      }
      AddSequenceCommitment(request_batch.sequence_number + kSequenceCommitmentGap, commitment);

      // Ensure this is the next request that we expect.
      if (request_batch.sequence_number == 0) {
        RELEASE_ASSERT(committed_request_batches.empty());
      } else {
        RELEASE_ASSERT(request_batch.sequence_number ==
                       committed_request_batches.back().sequence_number + 1);
      }

      // Ensure this is the state commitment we expect.
      RELEASE_ASSERT(request_batch.sequence_commitment ==
                     HashFromInt(request_batch.sequence_number));

      // Add this to our locally committed requests.
      committed_request_batches.emplace_back(request_batch);

      // And add it to our committed request integers.
      for (const auto& payload : request_batch.request_payloads) {
        committed_request_integers.emplace(RequestDataToInteger(payload.data));
      }
    }

    virtual void NetworkFinished(const FinalisedNetworkReceipt& receipt) override {
      RELEASE_ASSERT(!finalised_network_receipt);
      RELEASE_ASSERT(committed_request_batches.size() ==
                     fuzzer.network_setup.total_num_request_batches);
      finalised_network_receipt = receipt;
    }

    virtual bool ValidateRequests(PbftNetworkDescriptor network_descriptor,
                                  Span<const RequestPayload> requests) const override {
      RELEASE_ASSERT(network_descriptor == kNetworkDescriptor);
      return true;
    }

    virtual PbftExecutionStatus GetRequestExecutionStatus(const RequestPayload& request) override {
      if (committed_request_integers.count(RequestDataToInteger(request.data))) {
        return PbftExecutionStatus::CAN_NEVER_BE_EXECUTED;
      } else {
        return PbftExecutionStatus::CAN_BE_EXECUTED;
      }
    }

    virtual void AddRequestToProposalPool(const RequestPayload& unvalidated_request) override {
      if (!ValidateRequest(kNetworkDescriptor, unvalidated_request)) {
        return;
      }

      proposal_pool.emplace(unvalidated_request.payload_hash, unvalidated_request);
    }

    virtual std::vector<RequestPayload>
    GetRequestsToProposeFromProposalPool(PbftNetworkDescriptor, SequenceNumber) override {
      std::vector<RequestPayload> requests;
      for (const auto& request : proposal_pool) {
        requests.emplace_back(request.second);
      }
      proposal_pool.clear();
      return requests;
    }

    virtual Optional<Hash> GetSequenceCommitment(const PbftNetworkDescriptor network_descriptor,
                                                 const SequenceNumber sequence_number) override {
      auto it = local_sequence_commitments.find(sequence_number);
      if (it == local_sequence_commitments.end()) {
        return std::nullopt;
      }
      return it->second;
    }

    void AddSequenceCommitment(SequenceNumber sequence_number, Hash commitment) {
      RELEASE_ASSERT(!local_sequence_commitments.count(sequence_number));
      local_sequence_commitments.emplace(sequence_number, commitment);
    }

    void SendMessageToPeer(const Address& peer, const PbftMessage& message) override {
      pending_sent_messages[peer].emplace_back(message);
    }

    void SendMessageToAllPeers(const PbftMessage& message) override {
      for (const auto& [peer_address, _] : fuzzer.run_data->nodes) {
        if (peer_address != our_address) {
          pending_sent_messages[peer_address].emplace_back(message);
        }
      }
    }

    void FlushMessages() override {
      for (const auto& [peer, pending_messages] : pending_sent_messages) {
        auto& flushed_messages = flushed_sent_messages[peer];
        flushed_messages.insert(flushed_messages.end(), pending_messages.begin(),
                                pending_messages.end());
      }
      pending_sent_messages.clear();
    }
  };

  struct Node {
    TestUser user;
    StorageDatabase storage_database;
    NodePbftInterface pbft_interface;
    PbftNode pbft_node;
    bool running = true;

    Node(PbftFuzzer& fuzzer, const TestUser& user, std::mt19937& generator)
    : user{user}
    , storage_database{NewTestWorkDir("pbft"), {}}
    , pbft_interface{fuzzer, generator, user.address, pbft_node}
    , pbft_node{fuzzer.parameters,
                fuzzer.network_setup,
                storage_database,
                *user.private_keys,
                fuzzer.epoch_data,
                pbft_interface,
                fuzzer.run_data->current_time} {}
  };

  // This is a request that is sent at a random point during the run.
  struct RequestData {
    Address node;
    RealClock::time_point time_to_send;
    std::size_t request_integer;
    bool has_been_sent = false;
  };

  // This is the data for a given run. This is reset for every fuzzer run.
  struct RunData {
    OrderedMap<Address, std::unique_ptr<Node>> nodes;
    std::vector<RequestData> requests;
    RealClock::time_point current_time{};
    OrderedMap<SequenceNumber, RequestBatch> all_committed_request_batches;
  };

  PbftParameters parameters = []() {
    PbftParameters parameters;
    // We intentionally provide incorrect state commitments in this fuzzer so should not crash the
    // process.
    parameters.local_parameters.should_continue_on_divergence = true;
    return parameters;
  }();
  PbftNetworkSetup network_setup = []() {
    PbftNetworkSetup setup;
    setup.network_descriptor = kNetworkDescriptor;
    return setup;
  }();
  TestUserSet validator_set = TestUserSet::CreateNonRandomUserSet(0, kNumNodes);
  EpochData epoch_data{0, validator_set.GetNodes()};
  Optional<RunData> run_data;

  bool Run(std::size_t seed) {
    // Create the generator.
    std::mt19937 generator(seed);

    // Reset the nodes.
    run_data = RunData{};
    for (std::size_t i = 0; i < kNumNodes; i++) {
      run_data->nodes.emplace(validator_set[i].address,
                              std::make_unique<Node>(*this, validator_set[i], generator));
    }

    // Potentially disconnect one node (pbft can still be reached with one node disabled).
    bool one_node_disconnected = RandomDouble(0.0, 1.0, generator) < 0.3;
    if (one_node_disconnected) {
      std::size_t node_to_disconnect =
          RandomInteger<std::size_t>(0, run_data->nodes.size() - 1, generator);
      run_data->nodes[validator_set[node_to_disconnect].address]->running = false;
    }

    // If we are not disconnecting any nodes, potentially run incorrect sequence commitments on
    // one node.
    bool one_node_incorrect_commitments =
        !one_node_disconnected && RandomDouble(0.0, 1.0, generator) < 0.3;
    if (one_node_incorrect_commitments) {
      std::size_t node_to_make_incorect =
          RandomInteger<std::size_t>(0, run_data->nodes.size() - 1, generator);
      run_data->nodes[validator_set[node_to_make_incorect].address]
          ->pbft_interface.incorrect_commitments = true;
    }

    // Choose a drop message probability.
    double drop_message_probability = RandomDouble(0.0, 0.3, generator);
    if (one_node_disconnected) {
      // If one of the nodes is disconnected, then all remaining nodes must reach pbft. Reduce
      // the likelihood this can happen otherwise runs can take a long time.
      drop_message_probability = RandomDouble(0.0, 0.2, generator);
    }
    // drop_message_probability = 0.0;

    // And set the first sequence commitments on every node.
    for (const auto& [_, node] : run_data->nodes) {
      for (SequenceNumber sequence_number = 0; sequence_number < kSequenceCommitmentGap &&
           sequence_number < network_setup.total_num_request_batches;
           sequence_number++) {
        Hash commitment = HashFromInt(sequence_number);
        if (node->pbft_interface.incorrect_commitments) {
          GenerateNonRandomBytes(generator, commitment);
        }
        node->pbft_interface.AddSequenceCommitment(sequence_number, commitment);
      }
    }

    // Fill in the requests that we will send.
    std::size_t num_requests = RandomInteger(1, 15, generator);
    std::uint64_t next_request_time = 0;
    for (std::size_t i = 0; i < num_requests; i++) {
      next_request_time += RandomInteger(0, 2000, generator);

      RequestData request;
      // Choose a node that is connected.
      while (true) {
        request.node =
            validator_set[RandomInteger<std::size_t>(0, run_data->nodes.size() - 1, generator)]
                .address;
        if (run_data->nodes.at(request.node)->running) {
          break;
        }
      }
      request.time_to_send = UnixMillisToTimePoint(next_request_time);
      request.request_integer = i;
      request.has_been_sent = false;
      run_data->requests.emplace_back(request);
    }

    spdlog::info(
        "Fuzzer running on seed {}. Aiming to reach {} requests with drop probability {} and "
        "{} node disconnected and {} with incorrect commitments.",
        seed, num_requests, drop_message_probability, one_node_disconnected ? 1 : 0,
        one_node_incorrect_commitments ? 1 : 0);

    // Tick all nodes until every node has reached the same request height.
    while (true) {
      // See if we should send any requests.
      SendRequests();

      // Tick the nodes.
      TickNodes(drop_message_probability, generator);

      // Verify the nodes.
      VerifyNodes();

      // See if the run has finished.
      if (HasFinishedRun()) {
        // Stop with success.
        return true;
      }
    }
  }

  void SendRequests() {
    // See if we should send any requests.
    for (RequestData& request : run_data->requests) {
      if (!request.has_been_sent && run_data->current_time >= request.time_to_send) {
        // Send this request.
        spdlog::info("Fuzzer sending request int {} from replica {}", request.request_integer,
                     AddressToHexString(request.node));
        run_data->nodes[request.node]->pbft_node.SendRequest(
            IntegerToRequestData(request.request_integer));
        request.has_been_sent = true;
      }
    }
  }

  void TickNodes(double drop_message_probability, std::mt19937& generator) {
    for (auto& [_, node] : run_data->nodes) {
      if (!node->running) {
        // This node is not running.
        continue;
      }

      // Tick the pbft manager.
      node->pbft_node.Tick(run_data->current_time);

      // Then pull out any messages sent to other nodes. This must be processed in a deterministic
      // order.
      for (auto& [_, other_node] : run_data->nodes) {
        const auto& peer_address = other_node->user.address;
        auto& messages = node->pbft_interface.flushed_sent_messages[peer_address];
        for (const auto& pbft_message : messages) {
          if (!node->running) {
            // The sending node is not running. Drop the message.
            continue;
          }

          if (!other_node->running) {
            // The receiving node is not running. Drop the message.
            continue;
          }

          // Decide if we should drop this message.
          bool should_drop = RandomDouble(0.0, 1.0, generator) < drop_message_probability;

          if (!should_drop) {
            // Receive this message on the associated peer.
            other_node->pbft_node.ReceivedMessage(std::move(pbft_message));
          }
        }
        messages.clear();
      }
    }

    // Advance time.
    run_data->current_time += std::chrono::milliseconds(10);
  }

  void VerifyNodes() {
    // Verify that all nodes have identical requests for each committed sequence number.
    UnorderedMap<SequenceNumber, RequestBatch> committed_request_batches;
    for (const auto& [_, node] : run_data->nodes) {
      if (!node->running) {
        // This node is not running.
        continue;
      }

      if (node->pbft_interface.incorrect_commitments) {
        // This node is using incorrect commitments so is not expected to make progress.
        continue;
      }

      for (const RequestBatch& committed_request : node->pbft_interface.committed_request_batches) {
        if (!committed_request_batches.count(committed_request.sequence_number)) {
          committed_request_batches[committed_request.sequence_number] = committed_request;
        }

        if (committed_request_batches.at(committed_request.sequence_number).request_batch_hash !=
            committed_request.request_batch_hash) {
          spdlog::warn("Have conflicting committed request at sequence number {}",
                       committed_request.sequence_number);
          RELEASE_ASSERT(false && "conflicting_committed_request_batches");
        }
      }
    }
  }

  bool HasFinishedRun() {
    // See if all requests have been executed on all connected nodes.
    for (const auto& [_, node] : run_data->nodes) {
      if (!node->running) {
        // This node is not running.
        continue;
      }

      if (node->pbft_interface.incorrect_commitments) {
        // This node is using incorrect commitments so is not expected to make progress.
        continue;
      }

      RELEASE_ASSERT(node->pbft_interface.committed_request_integers.size() <=
                     run_data->requests.size());
      if (node->pbft_interface.committed_request_integers.size() < run_data->requests.size()) {
        return false;
      }
    }

    // All requests have been committed on all connected nodes. See if all connected nodes have
    // committed the same number of requests.
    Optional<Node&> first_connected_node;
    for (const auto& [_, node] : run_data->nodes) {
      if (!node->running) {
        // This node is not running.
        continue;
      }

      if (node->pbft_interface.incorrect_commitments) {
        // This node is using incorrect commitments so is not expected to make progress.
        continue;
      }

      if (!first_connected_node) {
        first_connected_node = *node;
      }

      if (first_connected_node->pbft_interface.committed_request_batches.size() !=
          node->pbft_interface.committed_request_batches.size()) {
        // This node has a different number of committed requests to another node.
        return false;
      }
    }

    // All connected nodes have the same committed requests. Make sure they are identical.
    RELEASE_ASSERT(first_connected_node);
    for (const auto& [_, node] : run_data->nodes) {
      if (!node->running) {
        // This node is not running.
        continue;
      }

      if (node->pbft_interface.incorrect_commitments) {
        // This node is using incorrect commitments so is not expected to make progress.
        continue;
      }

      for (std::size_t i = 0; i < node->pbft_interface.committed_request_batches.size(); i++) {
        RELEASE_ASSERT(
            first_connected_node->pbft_interface.committed_request_batches[i].request_batch_hash ==
            node->pbft_interface.committed_request_batches[i].request_batch_hash);
      }
    }

    return true;
  }

  static std::vector<std::uint8_t> IntegerToRequestData(std::size_t i) {
    std::vector<std::uint8_t> data;
    data.resize(sizeof(i));
    memcpy(data.data(), &i, sizeof(i));
    return data;
  }

  static std::size_t RequestDataToInteger(const std::vector<std::uint8_t>& data) {
    RELEASE_ASSERT(data.size() == sizeof(std::size_t));
    std::size_t value;
    memcpy(&value, data.data(), sizeof(value));
    return value;
  }
};

int main() {
  PbftFuzzer fuzzer;
  for (std::size_t seed = 1007; seed <= 10000; seed++) {
    bool result = fuzzer.Run(seed);
    if (!result) {
      spdlog::info("Fuzzer failed with seed {}", seed);
      RELEASE_ASSERT(false);
    } else {
      spdlog::info("Fuzzer succeeded with seed {}", seed);
    }
    // break;
  }
  spdlog::info("Finished successfully");
}