#include "somnia/pbft/pbft_node.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::pbft;
using testing::ElementsAre;
using testing::UnorderedElementsAre;

struct PbftTest : public testing::Test {
  static constexpr PbftNetworkDescriptor kNetworkDescriptor = {100, ZeroHash()};
  // When sequence number N is committed, we set the sequence commitment for N +
  // `kSequenceCommitmentGap`.
  static constexpr std::size_t kSequenceCommitmentGap = 10;

  struct NodePbftInterface : PbftInterface {
    PbftTest& test;
    std::size_t node_index;
    PbftNode& pbft_node;
    std::vector<RequestBatch> committed_request_batches;
    UnorderedSet<std::size_t> committed_request_integers;
    Address our_address;
    OrderedMap<Hash, RequestPayload> proposal_pool;
    UnorderedMap<SequenceNumber, Hash> local_sequence_commitments;
    bool auto_fill_sequence_commitments = true;
    OrderedMap<Address, std::vector<PbftMessage>> pending_sent_messages;
    OrderedMap<Address, std::vector<PbftMessage>> flushed_sent_messages;
    Optional<FinalisedNetworkReceipt> finalised_network_receipt;

    NodePbftInterface(PbftTest& test, std::size_t node_index, PbftNode& pbft_node,
                      const Address& our_address)
    : test{test}, node_index{node_index}, pbft_node{pbft_node}, our_address{our_address} {}

    virtual void RequestBatchCommitted(const RequestBatch& request_batch) override {
      RELEASE_ASSERT(request_batch.network_descriptor ==
                     test.nodes.at(our_address)->node_network_setup.network_descriptor);

      // Apply the sequence commitment for the future sequence number.
      if (request_batch.sequence_number + kSequenceCommitmentGap <
          test.network_setup.total_num_request_batches) {
        if (Optional<Hash> commitment = test.GetNodeSequenceCommitment(
                node_index, request_batch.sequence_number + kSequenceCommitmentGap)) {
          AddSequenceCommitment(request_batch.sequence_number + kSequenceCommitmentGap,
                                *commitment);
        }
      }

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
                     test.network_setup.total_num_request_batches);
      finalised_network_receipt = receipt;
    }

    virtual bool ValidateRequests(PbftNetworkDescriptor network_descriptor,
                                  Span<const RequestPayload> requests) const override {
      RELEASE_ASSERT(network_descriptor ==
                     test.nodes.at(our_address)->node_network_setup.network_descriptor);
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
      RELEASE_ASSERT(ValidateRequest(
          test.nodes.at(our_address)->node_network_setup.network_descriptor, unvalidated_request));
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

    void AddSequenceCommitment(SequenceNumber sequence_number, Hash commitment,
                               bool force_override = false) {
      if (!force_override) {
        RELEASE_ASSERT(!local_sequence_commitments.count(sequence_number));
      }
      local_sequence_commitments.emplace(sequence_number, commitment);
    }

    void SendMessageToPeer(const Address& peer, const PbftMessage& message) override {
      pending_sent_messages[peer].emplace_back(message);
    }

    void SendMessageToAllPeers(const PbftMessage& message) override {
      for (const auto& [peer_address, _] : test.nodes) {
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
    std::size_t node_index;
    TestUser user;
    PbftNetworkSetup node_network_setup;
    StorageDatabase storage_database;
    NodePbftInterface pbft_interface;
    PbftNode pbft_node;
    bool running = true;

    Node(std::size_t node_index, const PbftParameters& parameters, PbftTest& test,
         const TestUser& user, PbftNetworkSetup node_network_setup)
    : node_index{node_index}
    , user{user}
    , node_network_setup{node_network_setup}
    , storage_database{test.test_directory + "/" + std::to_string(node_index), {}}
    , pbft_interface{test, node_index, pbft_node, user.address}
    , pbft_node{parameters,       node_network_setup, storage_database, *user.private_keys,
                *test.epoch_data, pbft_interface,     test.current_time} {}
  };

  PbftParameters parameters;
  PbftNetworkSetup network_setup = []() {
    PbftNetworkSetup setup;
    setup.network_descriptor = kNetworkDescriptor;
    return setup;
  }();
  std::unique_ptr<TestUserSet> validator_set;
  std::unique_ptr<EpochData> epoch_data;
  std::string test_directory = NewTestWorkDir("pbft");
  OrderedMap<Address, std::unique_ptr<Node>> nodes;
  OrderedMap<std::size_t, PbftNetworkSetup> network_setup_overrides;
  RealClock::time_point current_time{};
  OrderedMap<std::size_t, OrderedMap<SequenceNumber, Optional<Hash>>> sequence_commitment_overrides;
  OrderedMap<std::size_t, PbftParameters> parameter_overrides;

  void SetupNodes(std::size_t num_nodes) {
    validator_set =
        std::make_unique<TestUserSet>(TestUserSet::CreateNonRandomUserSet(0, num_nodes));
    epoch_data = std::make_unique<EpochData>(0, validator_set->GetNodes());

    // Create the nodes.
    nodes.clear();
    for (std::size_t i = 0; i < num_nodes; i++) {
      PbftNetworkSetup node_network_setup = network_setup;
      if (network_setup_overrides.contains(i)) {
        node_network_setup = network_setup_overrides.at(i);
      }
      PbftParameters node_parameters = parameters;
      if (parameter_overrides.contains(i)) {
        node_parameters = parameter_overrides.at(i);
      }
      nodes.emplace((*validator_set)[i].address,
                    std::make_unique<Node>(i, node_parameters, *this, (*validator_set)[i],
                                           node_network_setup));
    }

    // And set the first sequence commitments on every node.
    for (const auto& [_, node] : nodes) {
      for (SequenceNumber sequence_number = 0; sequence_number < kSequenceCommitmentGap &&
           sequence_number < network_setup.total_num_request_batches;
           sequence_number++) {
        if (Optional<Hash> commitment =
                GetNodeSequenceCommitment(node->node_index, sequence_number)) {
          node->pbft_interface.AddSequenceCommitment(sequence_number, *commitment);
        }
      }
    }
  }

  // This will change what the test harness commits to for each sequence number. By default the
  // commitment is HashFromInt(sequence_number).
  void AddSequenceCommitmentOverride(std::size_t node_index, SequenceNumber sequence_number,
                                     Optional<Hash> commitment) {
    sequence_commitment_overrides[node_index][sequence_number] = commitment;
  }

  void AddParameterOverride(std::size_t node_index, const PbftParameters& node_parameters) {
    parameter_overrides[node_index] = node_parameters;
  }

  Optional<Hash> GetNodeSequenceCommitment(std::size_t node_index, SequenceNumber sequence_number) {
    if (sequence_commitment_overrides.count(node_index) &&
        sequence_commitment_overrides.at(node_index).count(sequence_number)) {
      return sequence_commitment_overrides.at(node_index).at(sequence_number);
    } else {
      return HashFromInt(sequence_number);
    }
  }

  void TickNodes(RealClock::duration duration = std::chrono::seconds(1)) {
    auto start_time = current_time;
    do {
      for (auto& [_, node] : nodes) {
        if (!node->running) {
          // This node is not running.
          continue;
        }

        // Tick the pbft manager.
        node->pbft_node.Tick(current_time);

        // Then pull out any messages sent to other nodes. This must be processed in a deterministic
        // order.
        for (auto& [_, other_node] : nodes) {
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

            // Receive this message on the associated peer.
            other_node->pbft_node.ReceivedMessage(std::move(pbft_message));
          }
          messages.clear();
        }
      }

      // Advance time.
      current_time += std::chrono::milliseconds(10);
    } while (current_time < start_time + duration);
  }

  std::size_t GetNumNodes() const {
    return nodes.size();
  }

  Node& GetNode(std::size_t node_index) {
    return *nodes.at((*validator_set)[node_index].address);
  }

  std::uint64_t GetNodeVoteCount(std::size_t node_index) {
    return epoch_data->committee_nodes[node_index].num_votes;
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

TEST_F(PbftTest, AllConnected) {
  // Setup the nodes.
  SetupNodes(4);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // Send another request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(4 + node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3, 4, 5, 6, 7));
  }
}

TEST_F(PbftTest, FinalisedNetwork) {
  // Limit the network to 4 request batches.
  network_setup.total_num_request_batches = 4;

  // Setup the nodes.
  SetupNodes(4);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // We should have committed exactly 4 request batches.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_EQ(GetNode(node_index).pbft_interface.committed_request_batches.size(), 4);
  }
}

TEST_F(PbftTest, OneFaultyNode) {
  // Setup the nodes.
  SetupNodes(4);

  // Disconnect the first node.
  GetNode(0).running = false;

  // This test requires the faulty node to have less than f + 1 votes.
  EXPECT_LT(GetNodeVoteCount(0), kFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes, enough to handle a view change.
  TickNodes(std::chrono::seconds(30));

  // We should have committed the last three requests on every connected node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    if (GetNode(node_index).running) {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(1, 2, 3));
    } else {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre());
    }
  }
}

TEST_F(PbftTest, TwoFaultyNodes) {
  // Setup the nodes.
  SetupNodes(4);

  // Disconnect the first two nodes.
  GetNode(0).running = false;
  GetNode(1).running = false;

  // This test requires non-faulty nodes to have less than 2f + 1 votes.
  EXPECT_LT(kTotalCommitteeVotes - GetNodeVoteCount(0) - GetNodeVoteCount(1), kTwoFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should not have committed anything on any node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre());
  }
}

TEST_F(PbftTest, LateJoiner) {
  // Checkpoint every request, so that the late joining works after any request.
  parameters.protocol_parameters.checkpoint_request_batch_interval = 1;

  // Slow down the tick rate so that we can run for a long time during this test.
  parameters.local_parameters.target_request_batch_interval = std::chrono::milliseconds(500);

  // Setup the nodes.
  SetupNodes(4);

  // Disconnect the first node.
  GetNode(0).running = false;

  // This test requires the faulty node to have less than f + 1 votes.
  EXPECT_LT(GetNodeVoteCount(0), kFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes, enough for a view change.
  TickNodes(std::chrono::seconds(30));

  // We should have committed the last three requests on every connected node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    if (GetNode(node_index).running) {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(1, 2, 3));
    } else {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre());
    }
  }

  // Connect the first node.
  GetNode(0).running = true;

  // Tick the nodes for a while, until the late joining node can receive the latest checkpoint.
  TickNodes(std::chrono::seconds(50));

  // We should have committed all requests on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // Send another request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(4 + node_index));
  }

  // Tick the nodes, enough for a view change.
  TickNodes(std::chrono::seconds(30));

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3, 4, 5, 6, 7));
  }
}

TEST_F(PbftTest, NonCommitmentQuorum) {
  const std::size_t num_nodes = 4;

  // Set the last two nodes to have a different state commitment for the fourth request batch,
  // meaning quorum will not be reached.
  AddSequenceCommitmentOverride(num_nodes - 2, 3, ZeroHash());
  AddSequenceCommitmentOverride(num_nodes - 1, 3, ZeroHash());

  // Setup the nodes.
  SetupNodes(num_nodes);

  // This test requires non-faulty nodes to have less than 2f + 1 votes.
  EXPECT_LT(
      kTotalCommitteeVotes - GetNodeVoteCount(num_nodes - 2) - GetNodeVoteCount(num_nodes - 1),
      kTwoFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // Send another request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(4 + node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should only have committed up to sequence 2 on all nodes, as that was the last quorum.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_EQ(GetNode(node_index).pbft_interface.committed_request_batches.back().sequence_number,
              2);
  }
}

TEST_F(PbftTest, MissingCommitmentsQuorum) {
  const std::size_t num_nodes = 4;
  const std::size_t faulty_node_index = num_nodes - 1;

  // Set the last node to not submit a state commitment for some future request batch.
  const std::size_t problematic_sequence_number = 10;
  AddSequenceCommitmentOverride(faulty_node_index, problematic_sequence_number, std::nullopt);

  // Setup the nodes.
  SetupNodes(num_nodes);

  // This test requires the faulty node to have less than f + 1 votes.
  EXPECT_LT(GetNodeVoteCount(faulty_node_index), kFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes until the faulty node have submitted request batches up until the problematic
  // sequence number.
  const auto& faulty_node_committed_batches =
      GetNode(faulty_node_index).pbft_interface.committed_request_batches;
  while (faulty_node_committed_batches.empty() ||
         faulty_node_committed_batches.back().sequence_number < problematic_sequence_number - 1) {
    TickNodes();
  }

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // Send another request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(4 + node_index));
  }

  // Tick the nodes.
  TickNodes();

  // The properly working node should still be able to progress, as they have quorum. The faulty
  // node would not have committed any further request batches as they don't yet have the sequence
  // commitment it needs for the problematic batch locally.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    if (node_index != faulty_node_index) {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(0, 1, 2, 3, 4, 5, 6, 7));
    } else {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(0, 1, 2, 3));
    }
  }

  // Manually override the faulty node to have the correct sequence commitment.
  Hash correct_sequence_commitment =
      GetNode(0)
          .pbft_interface.GetSequenceCommitment(kNetworkDescriptor, problematic_sequence_number)
          .value();
  GetNode(faulty_node_index)
      .pbft_interface.AddSequenceCommitment(problematic_sequence_number,
                                            correct_sequence_commitment, true);

  // Then tick the nodes until the faulty node catches up.
  const auto& faulty_node_committed_request_integers =
      GetNode(faulty_node_index).pbft_interface.committed_request_integers;
  const auto& working_node_committed_request_integers =
      GetNode(0).pbft_interface.committed_request_integers;
  while (faulty_node_committed_request_integers.size() <
         working_node_committed_request_integers.size()) {
    TickNodes();
  }

  // The nodes should now see the same requests committed.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3, 4, 5, 6, 7));
  }
}

TEST_F(PbftTest, MissingCommitmentsNoQuorum) {
  const std::size_t num_nodes = 4;

  // Set the last two nodes to not submit a state commitment for the fourth request batch, meaning
  // quorum will not be reached.
  AddSequenceCommitmentOverride(num_nodes - 2, 3, std::nullopt);
  AddSequenceCommitmentOverride(num_nodes - 1, 3, std::nullopt);

  // Setup the nodes.
  SetupNodes(num_nodes);

  // This test requires non-faulty nodes to have less than 2f + 1 votes.
  EXPECT_LT(
      kTotalCommitteeVotes - GetNodeVoteCount(num_nodes - 2) - GetNodeVoteCount(num_nodes - 1),
      kTwoFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // Send another request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(4 + node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should only have committed up to sequence 2 on all nodes, as that was the last quorum.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_EQ(GetNode(node_index).pbft_interface.committed_request_batches.back().sequence_number,
              2);
  }
}

TEST_F(PbftTest, AllNodesRestart) {
  // Setup the nodes.
  SetupNodes(4);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // Restart all nodes.
  SetupNodes(4);

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3));
  }

  // Send another request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(4 + node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3, 4, 5, 6, 7));
  }

  // Restart all nodes.
  SetupNodes(4);

  // Tick the nodes.
  TickNodes();

  // We should have committed every request on every node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2, 3, 4, 5, 6, 7));
  }
}

TEST_F(PbftTest, NodesRestartAfterViewChange) {
  // Checkpoint every request, so that the late joining works after any request.
  parameters.protocol_parameters.checkpoint_request_batch_interval = 1;

  // Slow down the tick rate so that we can run for a long time during this test.
  parameters.local_parameters.target_request_batch_interval = std::chrono::milliseconds(500);

  // Setup the nodes.
  SetupNodes(4);

  // Disconnect the first node.
  GetNode(0).running = false;

  // This test requires the faulty node to have less than f + 1 votes.
  EXPECT_LT(GetNodeVoteCount(0), kFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes, enough for a view change.
  TickNodes(std::chrono::seconds(30));

  // We should have committed the last three requests on every connected node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    if (GetNode(node_index).running) {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(1, 2, 3));
    } else {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre());
    }
  }

  // Restart all nodes.
  SetupNodes(4);

  // Re-disconnect the first node.
  GetNode(0).running = false;

  // Tick the nodes.
  TickNodes();

  // We should have committed the last three requests on every connected node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    if (GetNode(node_index).running) {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(1, 2, 3));
    } else {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre());
    }
  }

  // Send another request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(4 + node_index));
  }

  // Tick the nodes.
  TickNodes();

  // We should have committed six requests on every connected node.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    if (GetNode(node_index).running) {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(1, 2, 3, 5, 6, 7));
    } else {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre());
    }
  }

  // Re-connect the first node.
  GetNode(0).running = true;

  // Tick the nodes, long enough for the late joiner to catch up.
  TickNodes(std::chrono::seconds(30));

  // We should have committed seven requests on all connected nodes (the first request was sent on a
  // disconnected node which was then restarted).
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(1, 2, 3, 4, 5, 6, 7));
  }
}

TEST_F(PbftTest, SingleNodeWrongSpecId) {
  // Make the first node have an incorrect specification ID.
  network_setup_overrides[0] = network_setup;
  network_setup_overrides[0].network_descriptor.specification_id = NonRandomHash(100);

  // Setup the nodes.
  SetupNodes(4);

  // This test requires the incorrect node to have less than f + 1 votes.
  EXPECT_LT(GetNodeVoteCount(0), kFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes, enough to handle a view change.
  TickNodes(std::chrono::seconds(30));

  // We should have committed the last three requests on all correct nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    if (node_index != 0) {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre(1, 2, 3));
    } else {
      ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                  UnorderedElementsAre());
    }
  }
}

TEST_F(PbftTest, FinalisedNetworkReceipt) {
  // Limit the network to 128 request batches.
  network_setup.total_num_request_batches = 128;
  parameters.local_parameters.new_sequence_number_timeout_minimum = std::chrono::seconds(2);

  // Setup the nodes.
  SetupNodes(4);

  // Disconnect the last node.
  GetNode(3).running = false;

  // Send a request on each one of the first three nodes, separated in time so that they get sent in
  // different request batches.
  for (std::size_t node_index = 0; node_index < 3; node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
    TickNodes(std::chrono::seconds(1));
  }

  // Tick until the network is finished on the first three nodes.
  for (std::size_t node_index = 0; node_index < 3; node_index++) {
    while (GetNode(node_index).pbft_interface.committed_request_batches.size() !=
           network_setup.total_num_request_batches) {
      TickNodes(std::chrono::seconds(1));
    }
  }

  // We should have committed every request on the first three nodes.
  for (std::size_t node_index = 0; node_index < 3; node_index++) {
    ASSERT_THAT(GetNode(node_index).pbft_interface.committed_request_integers,
                UnorderedElementsAre(0, 1, 2));
  }

  // We should have committed no requests on the last node.
  ASSERT_THAT(GetNode(3).pbft_interface.committed_request_integers, UnorderedElementsAre());

  // The network is finished. Get a finalised network receipt.
  Optional<FinalisedNetworkReceipt> finalised_network_receipt =
      GetNode(0).pbft_interface.finalised_network_receipt;
  ASSERT_TRUE(finalised_network_receipt);

  // These should be identical over all connected nodes.
  for (std::size_t node_index = 1; node_index < 3; node_index++) {
    ASSERT_EQ(
        smash::SerialiseToVector(finalised_network_receipt),
        smash::SerialiseToVector(GetNode(node_index).pbft_interface.finalised_network_receipt));
  }

  // Apply the receipt to the last node (which is still disconnected).
  GetNode(3).pbft_node.ApplyFinalisedNetworkReceipt(*finalised_network_receipt);

  // This should cause the last node to commit all request batches.
  ASSERT_THAT(GetNode(3).pbft_interface.committed_request_integers, UnorderedElementsAre(0, 1, 2));

  // The last node should now have an identical finalised network receipt.
  ASSERT_EQ(smash::SerialiseToVector(finalised_network_receipt),
            smash::SerialiseToVector(GetNode(3).pbft_interface.finalised_network_receipt));
}

TEST_F(PbftTest, DisabledSigning) {
  // Disable signing on the last two nodes.
  PbftParameters disabled_signing_parameters = parameters;
  disabled_signing_parameters.local_parameters.disable_signing = true;
  AddParameterOverride(2, disabled_signing_parameters);
  AddParameterOverride(3, disabled_signing_parameters);

  // Setup the nodes.
  SetupNodes(4);

  // This test requires the non signing nodes to have over f + 1 votes.
  EXPECT_GE(GetNodeVoteCount(2) + GetNodeVoteCount(3), kFPlusOneVotes);

  // Send a request on each one of the nodes.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    GetNode(node_index).pbft_node.SendRequest(IntegerToRequestData(node_index));
  }

  // Tick the nodes.
  TickNodes(std::chrono::seconds(30));

  // No node should have committed any request batches, as quorum cannot be reached.
  for (std::size_t node_index = 0; node_index < GetNumNodes(); node_index++) {
    ASSERT_EQ(GetNode(node_index).pbft_interface.committed_request_integers.size(), 0);
  }
}

TEST(PBFTStateDivergence, Run) {
  // Grants access to the internal view change logic that determines what gets locked during a new
  // view
  struct PbftViewManagerTestWrapper final : public PbftViewManager {
    static void CallGetLockedRequestBatchesForNewView(
        const PbftNetworkSetup& network_setup, const EpochData& epoch_data,
        const PbftInterface& interface,
        const std::vector<LeaderViewChangeMessage>& view_change_messages,
        std::vector<ViewChangeRoundCertificateData>& rounds_to_commit,
        std::vector<std::pair<SequenceNumber, Optional<RequestBatch>>>& rounds_to_prepare) {
      GetLockedRequestBatchesForNewView(network_setup, epoch_data, interface, view_change_messages,
                                        rounds_to_commit, rounds_to_prepare);
    }
  };

  // Creates a fake request batch with unique payload and hash
  auto create_dummy_batch = [](SequenceNumber seq, int id) {
    RequestBatch batch;
    batch.network_descriptor = {100, {}};
    batch.sequence_number = seq;
    std::string data_str = "batch_data_" + std::to_string(id);
    std::vector<uint8_t> data(data_str.begin(), data_str.end());
    RequestPayload payload;
    payload.data = data;
    payload.payload_hash = payload.CalculatePayloadHash();
    batch.request_payloads.push_back(payload);
    batch.proposer_address = NonRandomAddress(id);
    batch.timestamp = 0;
    batch.sequence_commitment = HashFromInt(seq);
    batch.request_batch_hash = batch.CalculateHash();  // Ensures uniqueness
    return batch;
  };

  // Constructs a forged view change message from a validator, claiming they saw a given batch
  auto create_leader_view_change_message = [](ViewNumber old_view, SequenceNumber seq,
                                              const RequestBatch& batch,
                                              const crypto::PrivateKeys& keys) {
    LeaderViewChangeMessage msg;
    msg.network_descriptor = {100, {}};
    msg.old_view_number = old_view;
    msg.preprepared_rounds_above_checkpointed[seq] = {old_view, batch};
    msg.signature = ecdsa::CreateSignature(msg.GetMessageHash(), keys.GetECDSAPrivateKey());
    return msg;
  };

  // Implements only the parts needed to satisfy the API used by the view manager
  struct MockPbftInterface final : public PbftInterface {
  public:
    bool ValidateRequests(PbftNetworkDescriptor, Span<const RequestPayload>) const override {
      return true;
    }
    void RequestBatchCommitted(const RequestBatch&) override {}
    void NetworkFinished(const FinalisedNetworkReceipt&) override {}
    PbftExecutionStatus GetRequestExecutionStatus(const RequestPayload&) override {
      return PbftExecutionStatus::CAN_BE_EXECUTED;
    }
    void AddRequestToProposalPool(const RequestPayload&) override {}
    std::vector<RequestPayload> GetRequestsToProposeFromProposalPool(PbftNetworkDescriptor,
                                                                     SequenceNumber) override {
      return {};
    }
    Optional<Hash> GetSequenceCommitment(PbftNetworkDescriptor, SequenceNumber seq) override {
      return HashFromInt(seq);
    }
    void SendMessageToPeer(const Address&, const PbftMessage&) override {}
    void SendMessageToAllPeers(const PbftMessage&) override {}
    void FlushMessages() override {}
  };

  std::cerr << "Running State Divergence (F-2025-10995)" << std::endl;
  // STEP 1: Setup 4 validators (f = 1)
  TestUserSet validator_set = TestUserSet::CreateNonRandomUserSet(0, 4);
  EpochData epoch_data{0, validator_set.GetNodes()};
  PbftNetworkSetup network_setup{{100, {}}, 10};
  MockPbftInterface mock_interface;
  std::cerr << "Setup: 4-node committee (f=1). Quorum for locking a pre-prepare is f+1 = 2 votes."
            << std::endl;
  // STEP 2: Create 2 distinct batches (same sequence number, different content)
  const SequenceNumber target_seq = 0;
  const ViewNumber old_view = 0;
  RequestBatch batch_A = create_dummy_batch(target_seq, 1);
  RequestBatch batch_B = create_dummy_batch(target_seq, 2);
  EXPECT_NE(batch_A.request_batch_hash, batch_B.request_batch_hash)
      << "Batches must have different hashes for the test to be valid.";
  std::cerr << "Scenario: Byzantine leader sends conflicting batches for sequence 0:" << std::endl;
  std::cerr << "  - Node 1 sees Batch A (Hash: " << batch_A.request_batch_hash << ")" << std::endl;
  std::cerr << "  - Node 2 sees Batch B (Hash: " << batch_B.request_batch_hash << ")" << std::endl;
  // STEP 3: Simulate view change after timeout
  // Honest nodes report different batches to the new leader
  std::vector<LeaderViewChangeMessage> view_change_messages;
  view_change_messages.push_back(create_leader_view_change_message(old_view, target_seq, batch_A,
                                                                   *validator_set[1].private_keys));
  view_change_messages.push_back(create_leader_view_change_message(old_view, target_seq, batch_B,
                                                                   *validator_set[2].private_keys));
  std::cerr << "Simulating view change: New leader receives view change messages from Nodes 1 & 2."
            << std::endl;
  // STEP 4: Invoke target function to determine what gets locked
  std::vector<ViewChangeRoundCertificateData> rounds_to_commit;
  std::vector<std::pair<SequenceNumber, Optional<RequestBatch>>> rounds_to_prepare;
  PbftViewManagerTestWrapper::CallGetLockedRequestBatchesForNewView(
      network_setup, epoch_data, mock_interface, view_change_messages, rounds_to_commit,
      rounds_to_prepare);
  // STEP 5: Check whether a batch was wrongly locked with no f+1 quorum for the same batch
  for (const auto& [seq, batch_opt] : rounds_to_prepare) {
    ASSERT_FALSE(seq == target_seq && batch_opt.has_value())
        << "A batch for sequence " << seq
        << " was locked, despite no single batch having f+1 votes." << std::endl
        << "The flawed logic combined votes for different batches." << std::endl
        << "Locked Batch Hash: " << HashToHexString(batch_opt->request_batch_hash) << std::endl;
  }
}
