#include "gtest/gtest.h"
#include "somnia/lib/common_basic.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_byzantine_configurations.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_checkpoint_byzantine.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_round_byzantine.h"
#include "somnia/pbft/pbft_byzantine_test/pbft_view_byzantine.h"
#include "somnia/pbft/pbft_node.h"
#include "somnia/pbft/pbft_parameters.h"
#include "somnia/pbft/pbft_types.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <limits>

using namespace somnia;
using namespace somnia::pbft;
using namespace somnia::pbft::byzantine_test;

struct PbftByzantineTestParameter {
  // Google test mandates that each parameterised test has a unique name. This static index ensures
  // that.
  static inline std::size_t unnamed_test_index = 0;

  PbftByzantineConfiguration byzantine_configuration;
  std::string test_name = fmt::format("UnnamedTest{}", unnamed_test_index++);
};

static constexpr RealClock::duration kRequestTimeInterval = std::chrono::milliseconds(20);
static constexpr RealClock::duration kTickTimeInterval = std::chrono::milliseconds(100);
static constexpr RealClock::duration NumTicks(std::size_t n) {
  return n * kTickTimeInterval;
}

static constexpr RealClock::duration kPeriodicalForcedTimeoutInterval = NumTicks(5);

static PbftLocalParameters kPbftLocalTestParameters = []() {
  // These parameters are configured to ensure some activity across all PbftNode state managers
  // throughout the runtime of these tests.
  PbftLocalParameters parameters;
  parameters.checkpoint_broadcast_interval = NumTicks(5);
  parameters.sent_request_initial_broadcast_timeout = NumTicks(5);
  parameters.sent_request_max_broadcast_timeout = NumTicks(20);
  parameters.received_request_timeout_minimum = NumTicks(10);
  parameters.new_sequence_number_timeout_minimum = NumTicks(10);
  parameters.view_change_initial_rebroadcast_interval = NumTicks(10);
  parameters.view_change_max_rebroadcast_interval = NumTicks(20);
  parameters.new_view_initial_timeout = NumTicks(5);
  parameters.new_view_max_timeout = NumTicks(20);
  parameters.fetch_missing_requests_resource_system_parameters = []() {
    ResourceSystemParameters parameters;
    parameters.initial_request_timeout = NumTicks(5);
    parameters.max_request_timeout = NumTicks(20);
    return parameters;
  }();

  return parameters;
}();

struct NetworkRequest {
  // NetworkRequest::Data is the request payload type used throughout our byzantine test harness.
  struct Data {
    // Some integer identifier of the request payload.
    std::size_t request_index;

    // Whether request data is valid from the perspective of the PBFT interface. A test fails if a
    // non-byzantine node commits a batch containing an invalid request payload.
    bool is_valid_request;

    bool operator==(const Data& other) const = default;

    static std::vector<std::uint8_t> Serialise(NetworkRequest::Data request_data) {
      std::vector<std::uint8_t> data;
      data.resize(sizeof(request_data));
      memcpy(data.data(), &request_data, sizeof(request_data));
      return data;
    }

    static NetworkRequest::Data Deserialise(const std::vector<std::uint8_t>& data) {
      RELEASE_ASSERT(data.size() == sizeof(NetworkRequest::Data));
      NetworkRequest::Data value;
      memcpy(&value, data.data(), sizeof(value));
      return value;
    }
  };

  Data data;
  RealClock::time_point time_to_send;
  std::size_t proposer_node_index;
  bool has_been_sent = false;
};

template <>
struct std::hash<NetworkRequest::Data> {
  auto operator()(const NetworkRequest::Data& data) const {
    std::hash<std::string_view> hash{};
    return hash(std::format("{}.{}", data.request_index, data.is_valid_request));
  }
};

struct PbftByzantineTestHarness : public testing::Test {
  static constexpr PbftNetworkDescriptor kNetworkDescriptor = {100, {}};

  // We run four nodes, meaning we can tolerate one of them being byzantine.
  static constexpr std::size_t kNumNodes = 4;
  static constexpr std::size_t kNumByzantineNodes = (kNumNodes - 1) / 3;
  static constexpr std::size_t kNumNonByzantineNodes = kNumNodes - kNumByzantineNodes;
  static_assert(kNumByzantineNodes > 0);

  static constexpr std::size_t kNumRequestPerProposer = 256;

  // When sequence number N is committed, we set the sequence commitment for N +
  // `kSequenceCommitmentGap`.
  static constexpr std::size_t kSequenceCommitmentGap = 10;

  void Initialise(PbftByzantineConfiguration byzantine_configuration) {
    std::vector<Address> non_byzantine_nodes;
    std::vector<Address> byzantine_nodes;

    // Connect non-byzantine nodes.
    for (std::size_t i = 0; i < kNumNonByzantineNodes; i++) {
      run_data.nodes.emplace(validator_set[i].address,
                             std::make_unique<TestNode>(*this, i, validator_set[i],
                                                        PbftByzantineConfiguration{}, false));
      non_byzantine_nodes.emplace_back(validator_set[i].address);
    }

    // Connect byzantine nodes using the given test configuration.
    for (std::size_t i = kNumNonByzantineNodes; i < kNumNonByzantineNodes + kNumByzantineNodes;
         i++) {
      run_data.nodes.emplace(
          validator_set[i].address,
          std::make_unique<TestNode>(*this, i, validator_set[i], byzantine_configuration, true));
      byzantine_nodes.emplace_back(validator_set[i].address);
    }

    spdlog::info("Starting PBFT byzantine test with non-byzantine nodes {} and byzantine nodes {}.",
                 non_byzantine_nodes, byzantine_nodes);

    // Fill in the requests that we will send from each node.
    for (std::size_t i = 0; i < kNumNodes; i++) {
      RealClock::time_point next_request_time{};
      const TestNode& node = *run_data.nodes.at(validator_set[i].address);
      for (std::size_t j = 0; j < kNumRequestPerProposer; j++) {
        // Provide some delay between sent requests.
        next_request_time += kRequestTimeInterval;

        // Create a NetworkRequest to track the state of this request.
        NetworkRequest request;
        request.proposer_node_index = i;
        request.time_to_send = next_request_time;
        request.has_been_sent = false;

        // Populate the request data and have byzantine nodes attempt to propose invalid requests.
        // Assign a unique index in each request payload.
        request.data =
            NetworkRequest::Data{kNumRequestPerProposer * i + j, !node.is_byzantine_node};

        // Keep track of how many valid requests we should expect at the end of the test.
        if (request.data.is_valid_request) {
          run_data.expected_num_requests++;
        }

        // Add this request to our run data.
        run_data.requests.emplace_back(std::move(request));
      }
    }

    // And set the first sequence commitments on every node.
    for (const auto& [_, node] : run_data.nodes) {
      for (SequenceNumber sequence_number = 0; sequence_number < kSequenceCommitmentGap &&
           sequence_number < network_setup.total_num_request_batches;
           sequence_number++) {
        node->pbft_interface.AddSequenceCommitment(sequence_number, HashFromInt(sequence_number));
      }
    }
  }

  struct NodePbftInterface : PbftInterface {
    PbftByzantineTestHarness& test_harness;
    PbftNode& pbft_node;
    std::vector<RequestBatch> committed_request_batches;
    UnorderedSet<NetworkRequest::Data> committed_request_data;
    Address our_address;
    bool is_byzantine_node;
    OrderedMap<Hash, RequestPayload> proposal_pool;
    UnorderedMap<SequenceNumber, Hash> local_sequence_commitments;
    OrderedMap<Address, std::vector<PbftMessage>> pending_sent_messages;
    OrderedMap<Address, std::vector<PbftMessage>> flushed_sent_messages;
    Optional<FinalisedNetworkReceipt> finalised_network_receipt;

    NodePbftInterface(PbftByzantineTestHarness& test_harness, Address our_address,
                      PbftNode& pbft_node, bool is_byzantine_node)
    : test_harness{test_harness}
    , pbft_node{pbft_node}
    , our_address{std::move(our_address)}
    , is_byzantine_node{is_byzantine_node} {}

    virtual void RequestBatchCommitted(const RequestBatch& request_batch) override {
      spdlog::info("{} RequestBatchCommitted seq {} txn hash {}", AddressToHexString(our_address),
                   request_batch.sequence_number,
                   HashToShortHexString(request_batch.request_batch_hash));

      for (const auto& payload : request_batch.request_payloads) {
        spdlog::info("{} committed payload hash {} int {}", AddressToHexString(our_address),
                     HashToShortHexString(payload.CalculatePayloadHash()),
                     NetworkRequest::Data::Deserialise(payload.data).request_index);
      }

      // Apply the sequence commitment for the future sequence number.
      AddSequenceCommitment(request_batch.sequence_number + kSequenceCommitmentGap,
                            HashFromInt(request_batch.sequence_number + kSequenceCommitmentGap));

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

      // And add it to our committed request data.
      for (const auto& payload : request_batch.request_payloads) {
        // This request data must only be committed once on each non-byzantine node.
        committed_request_data.insert(NetworkRequest::Data::Deserialise(payload.data));
      }
    }

    virtual void NetworkFinished(const FinalisedNetworkReceipt& receipt) override {
      RELEASE_ASSERT(!finalised_network_receipt);
      RELEASE_ASSERT(committed_request_batches.size() ==
                     test_harness.network_setup.total_num_request_batches);
      finalised_network_receipt = receipt;
    }

    virtual bool ValidateRequests(PbftNetworkDescriptor network_descriptor,
                                  Span<const RequestPayload> requests) const override {
      if (is_byzantine_node) {
        // Have byzantine nodes always approves of requests, even when they're invalid.
        return true;
      }

      if (network_descriptor != kNetworkDescriptor) {
        // This request batch is for the wrong network setup.
        return false;
      }

      for (const auto& request : requests) {
        NetworkRequest::Data request_data = NetworkRequest::Data::Deserialise(request.data);
        if (!request_data.is_valid_request) {
          // This request is incalid, fail the entire request batch.
          return false;
        }
      }

      return true;
    }

    virtual PbftExecutionStatus GetRequestExecutionStatus(const RequestPayload& request) override {
      if (committed_request_data.contains(NetworkRequest::Data::Deserialise(request.data))) {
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
      for (const auto& [peer_address, _] : test_harness.run_data.nodes) {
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

  struct TestNode {
    TestNode(PbftByzantineTestHarness& test_harness, std::size_t node_index, const TestUser& user,
             const PbftByzantineConfiguration& byzantine_configuration, bool is_byzantine_node)
    : node_index{node_index}
    , is_byzantine_node{is_byzantine_node}
    , user{user}
    , storage_database{NewTestWorkDir(fmt::format("pbft_{}", node_index)), {}}
    , pbft_interface{test_harness, user.address, pbft_node, is_byzantine_node}
    , pbft_node{test_harness.parameters,   test_harness.network_setup,
                storage_database,          *user.private_keys,
                test_harness.epoch_data,   pbft_interface,
                test_harness.current_time, byzantine_configuration.MakeFactory()} {}

    std::size_t node_index;
    bool is_byzantine_node;
    TestUser user;
    StorageDatabase storage_database;
    NodePbftInterface pbft_interface;
    PbftNode pbft_node;
  };

  struct RunData {
    OrderedMap<Address, std::unique_ptr<TestNode>> nodes;
    std::vector<NetworkRequest> requests;
    std::size_t expected_num_requests = 0;
  };

  PbftParameters parameters{PbftProtocolParameters{}, kPbftLocalTestParameters};
  PbftNetworkSetup network_setup{kNetworkDescriptor};
  TestUserSet validator_set = TestUserSet::CreateNonRandomUserSet(0, kNumNodes);
  EpochData epoch_data{0, validator_set.GetNodes()};
  RunData run_data;
  RealClock::time_point current_time{};
  RealClock::time_point next_forced_view_timeout_time =
      current_time + kPeriodicalForcedTimeoutInterval;
  std::size_t num_ticks = 0;

  bool Run() {
    // Tick all nodes until swe have processed all non-byzantine's nodes' requests.
    while (true) {
      // Advance time and tick counter.
      num_ticks++;
      current_time += kTickTimeInterval;

      // See if we should timeout PBFT views.
      MaybeTimeoutView();

      // See if we should send any requests.
      SendRequests();

      // Tick the nodes.
      TickNodes();

      // Verify the nodes.
      VerifyNodes();

      // See if the run has finished.
      if (HasFinishedRun()) {
        spdlog::info("PbftByzantineTestHarness completed run in {} ticks.", num_ticks);

        // Verify the requests.
        return VerifyRequests();
      }
    }
  }

  void MaybeTimeoutView() {
    // Periodically force a view change on nodes to test byzantine view message senders.
    if (current_time >= next_forced_view_timeout_time) {
      for (auto& [_, node] : run_data.nodes) {
        node->pbft_node.ForcePbftViewTimeout();
      }

      next_forced_view_timeout_time += kPeriodicalForcedTimeoutInterval;
    }
  }

  void SendRequests() {
    // See if we should send any requests.
    for (NetworkRequest& request : run_data.requests) {
      if (!request.has_been_sent && current_time >= request.time_to_send) {
        // Send this request.
        spdlog::info("Sending request {} from replica {}", request.data.request_index,
                     request.proposer_node_index);
        run_data.nodes[validator_set[request.proposer_node_index].address]->pbft_node.SendRequest(
            NetworkRequest::Data::Serialise(request.data));
        request.has_been_sent = true;
      }
    }
  }

  void TickNodes() {
    for (auto& [_, node] : run_data.nodes) {
      // Tick the pbft manager.
      node->pbft_node.Tick(current_time);

      // Then pull out any messages sent to other nodes. This must be processed in a deterministic
      // order.
      for (auto& [_, other_node] : run_data.nodes) {
        const auto& peer_address = other_node->user.address;
        auto& messages = node->pbft_interface.flushed_sent_messages[peer_address];
        for (const auto& pbft_message : messages) {
          // Receive this message on the associated peer.
          other_node->pbft_node.ReceivedMessage(std::move(pbft_message));
        }
        messages.clear();
      }
    }
  }

  void VerifyNodes() {
    // Verify that all nodes have identical requests for each committed sequence number.
    UnorderedMap<SequenceNumber, RequestBatch> committed_request_batches;
    for (const auto& [_, node] : run_data.nodes) {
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

  bool VerifyRequests() {
    // Collect sent requests from a non-byzantine node.
    auto& node = run_data.nodes[validator_set[0].address];
    std::unordered_set<std::size_t> sent_request_indices;
    for (const RequestBatch& committed_request : node->pbft_interface.committed_request_batches) {
      auto& request_payloads = committed_request.request_payloads;
      for (const RequestPayload& payload : request_payloads) {
        NetworkRequest::Data request_data = NetworkRequest::Data::Deserialise(payload.data);
        // Only valid requests should be committed by non-byzantine nodes.
        RELEASE_ASSERT(request_data.is_valid_request);
        sent_request_indices.insert(request_data.request_index);
      }
    }

    for (const auto& request : run_data.requests) {
      if (request.data.is_valid_request) {
        if (!sent_request_indices.contains(request.data.request_index)) {
          spdlog::error("Request {} was unexpectedly dropped by the network.",
                        request.data.request_index);
          return false;
        }
      }
    }

    return true;
  }

  bool HasFinishedRun() {
    // See if all requests have been executed on all connected nodes.
    for (const auto& [_, node] : run_data.nodes) {
      if (node->is_byzantine_node) {
        continue;
      }

      RELEASE_ASSERT(node->pbft_interface.committed_request_data.size() <=
                     run_data.expected_num_requests);

      if (node->pbft_interface.committed_request_data.size() < run_data.expected_num_requests) {
        return false;
      }
    }

    // All requests have been committed on all non-byzantine nodes. Make sure that their request
    // batches are identical.
    std::size_t minimum_num_request_batches = std::numeric_limits<std::size_t>::max();
    for (const auto& [_, node] : run_data.nodes) {
      if (node->is_byzantine_node) {
        continue;
      }

      minimum_num_request_batches = std::min(minimum_num_request_batches,
                                             node->pbft_interface.committed_request_batches.size());
    }

    Optional<TestNode&> first_connected_node;
    for (const auto& [_, node] : run_data.nodes) {
      if (node->is_byzantine_node) {
        continue;
      }

      if (!first_connected_node) {
        // We are using this node as reference, so it must not be a byzantine one.
        RELEASE_ASSERT(!node->is_byzantine_node);
        first_connected_node = *node;
      }

      for (std::size_t i = 0; i < minimum_num_request_batches; i++) {
        const auto& first_request_batch =
            first_connected_node->pbft_interface.committed_request_batches[i];
        const auto& other_request_batch = node->pbft_interface.committed_request_batches[i];
        if (first_request_batch.request_batch_hash != other_request_batch.request_batch_hash) {
          spdlog::critical(
              "Divergent commitment on non-byzantine nodes {}:{} vs {}:{}.",
              first_request_batch.sequence_number, first_request_batch.request_batch_hash,
              other_request_batch.sequence_number, other_request_batch.request_batch_hash);

          RELEASE_ASSERT(false);
        }
      }
    }

    return true;
  }
};

// The following individual test fixtures requires some manual configuration.
TEST_F(PbftByzantineTestHarness, PbftByzantineCustomKeyTest) {
  // This test can't be parameterised because `TestUser::CreateNonRandomUser()` segfaults when
  // called from a global namespace.

  TestUser custom_user = TestUser::CreateNonRandomUser(128, true);
  for (const auto& validator_user : validator_set) {
    // This custom user must be different from all existing validator nodes,
    RELEASE_ASSERT(validator_user.address != custom_user.address);
  }
  PbftByzantineConfiguration byzantine_configuration =
      PbftByzantineConfiguration{}
          .WithRoundConfig(PbftRoundManagerCustomKey::TestParameters{*custom_user.private_keys})
          .WithViewConfig(PbftViewManagerCustomKey::TestParameters{*custom_user.private_keys})
          .WithCheckpointConfig(
              PbftCheckpointManagerCustomKey::TestParameters{*custom_user.private_keys})
          .WithRequestSenderConfig(
              PbftRequestSenderCustomKey::TestParameters{*custom_user.private_keys});

  // Then intialise the test harness with this configuration.
  Initialise(byzantine_configuration);

  // And run the test, asserting succeed.
  ASSERT_TRUE(Run());
}

TEST_F(PbftByzantineTestHarness, PbftRoundManagerWithManyKeysSelfAgreeing) {
  // This test can't be parameterised because `TestUserSet::CreateNonRandomUserSet()` segfaults when
  // called from a global namespace.

  static constexpr std::size_t kNumPrivateKeys = 16;
  TestUserSet custom_users = TestUserSet::CreateNonRandomUserSet(128, kNumPrivateKeys, true);

  for (const auto& custom_user : custom_users) {
    // The custom users must be different from all existing validator nodes,
    for (const auto& validator_user : validator_set) {
      RELEASE_ASSERT(validator_user.address != custom_user.address);
    }
  }

  std::vector<crypto::PrivateKeys> custom_user_private_keys;
  for (const auto& custom_user : custom_users) {
    custom_user_private_keys.emplace_back(*custom_user.private_keys);
  }

  PbftByzantineConfiguration byzantine_configuration = PbftByzantineConfiguration{}.WithRoundConfig(
      PbftRoundManagerWithManyKeysSelfAgreeing::TestParameters{custom_user_private_keys});

  // Then intialise the test harness with this configuration.
  Initialise(byzantine_configuration);

  // And run the test, asserting succeed.
  ASSERT_TRUE(Run());
}

// A PbftByzantineTestHarness implementation for test configurations that can be trivially
// parameterised.
struct PbftByzantineParameterisedTestHarness
: public PbftByzantineTestHarness,
  public testing::WithParamInterface<PbftByzantineTestParameter> {
  PbftByzantineParameterisedTestHarness() {
    PbftByzantineConfiguration byzantine_configuration = GetParam().byzantine_configuration;
    PbftByzantineTestHarness::Initialise(byzantine_configuration);
  }
};

// The following are a group of byzantine test configurations which can be trivially parameterised
// into test fixtures via Google Test.
PbftByzantineTestParameter byzantine_test_cases[] = {
    // Test configurations with byzantine round managers.
    {PbftByzantineConfiguration{}.WithRoundConfig(PbftRoundManagerSilent::TestParameters{}),
     "SilentRoundManager"},
    {PbftByzantineConfiguration{}.WithRoundConfig(PbftRoundManagerRandom::TestParameters{0, true}),
     "RandomPrePrepare"},
    {PbftByzantineConfiguration{}.WithRoundConfig(PbftRoundManagerRandom::TestParameters{0, false}),
     "RandomRoundMessages"},
    {PbftByzantineConfiguration{}.WithRoundConfig(
         PbftRoundManagerConflictingPrePrepare::TestParameters{}),
     "ConflictingPrePrepareMessages"},

    // Test configurations with byzantine view managers.
    {PbftByzantineConfiguration{}.WithViewConfig(PbftViewManagerSilent::TestParameters{}),
     "SilentViewManager"},
    {PbftByzantineConfiguration{}.WithViewConfig(PbftViewManagerRandom::TestParameters{0}),
     "RandomViewMessages"},

    // Test configurations with byzantine checkpoint managers.
    {PbftByzantineConfiguration{}.WithCheckpointConfig(
         PbftCheckpointManagerSilent::TestParameters{}),
     "SilentCheckpointManager"},

    // Test configurations with byzantine request senders.
    {PbftByzantineConfiguration{}.WithRequestSenderConfig(
        PbftRequestSenderSilent::TestParameters{})},
};

INSTANTIATE_TEST_SUITE_P(
    PbftByzantineGroup, PbftByzantineParameterisedTestHarness,
    testing::ValuesIn(byzantine_test_cases),
    [](const testing::TestParamInfo<PbftByzantineParameterisedTestHarness::ParamType>& info) {
      return info.param.test_name;
    });

TEST_P(PbftByzantineParameterisedTestHarness, PbftByzantineParameterisedTest) {
  ASSERT_TRUE(Run());
}
