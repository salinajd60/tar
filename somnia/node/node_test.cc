#include "somnia/node/node.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/test/in_process_deployment.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

// We statically start a timer which exits the program if enough time has elapsed, to avoid putting
// timers in these integration tests. Bazel times out tests independently to this mechanism, but
// this just exists to avoid us leaving this test running accidentally (as it uses a lot of cores!).
static bool kBinaryTimeout = [] {
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::minutes(120));
    spdlog::fatal("Node test binary has timed out.");
  }).detach();
  return true;
}();

InProcessDeploymentParameters GetTestParameters() {
  InProcessDeploymentParameters parameters;
  ChainParametersLoader::ApplyLocalChainParameters(parameters.chain_parameters);
  // Make fast epochs.
  parameters.chain_parameters.protocol_parameters.ledger_blocks_per_epoch = 16;
  parameters.chain_parameters.protocol_parameters.ledger_block_commit_delay = 4;
  // Disable Prism compilation as it is yet to be thoroughly tested. This is tested in the
  // transaction exectutor and prism tests.
  parameters.chain_parameters.local_parameters.prism_parameters.enable_compiler = false;
  // Enable retention of more epochs as the epochs are very fast in these tests.
  parameters.chain_parameters.protocol_parameters.storage_database_protocol_parameters
      .protocol_temporary_min_age_in_epochs = 512;
  // Support historical state indices for the node tests, to exercise the indexing paths.
  parameters.chain_parameters.local_parameters.enable_historical_state_indices = true;
  // Always use the merkle batching to test that path.
  parameters.chain_parameters.protocol_parameters.minimum_transactions_for_merkle_signature = 0;
  // Allow nodes to start from any epoch to speed up the test.
  parameters.chain_parameters.local_parameters.fresh_startup_epoch_interval = 1;
  parameters.chain_parameters.local_parameters.peer_network_parameters
      .peer_connection_initial_backoff_period = std::chrono::milliseconds(0);
  parameters.chain_parameters.local_parameters.peer_network_parameters
      .peer_connection_max_backoff_period = std::chrono::milliseconds(0);
  // Crash the test if Cuthbert fails, instead of hanging the test.
  parameters.chain_parameters.local_parameters.cuthbert_parameters.fatally_exit_on_divergence =
      true;

  parameters.chain_parameters.local_parameters.data_connection_tracker_parameters =
      ServerConnectionTrackerParameters::WithNameAndLimits("data", 32 * 1024,
                                                           1000ull * 1024 * 1024 * 1024);
  parameters.chain_parameters.local_parameters.protocol_connection_tracker_parameters =
      ServerConnectionTrackerParameters::WithNameAndLimits("protocol", 32 * 1024,
                                                           1000ull * 1024 * 1024 * 1024);
  return parameters;
}

struct DefaultTestConfig {};
struct FastEpochConfig {};
struct BLSConfig {};
struct NodesNotInCommitteeConfig {};
struct ResumeNodeConfig {};
struct ResumeFromOldHistoryConfig {};
struct NoHistoryGapsConfig {};
struct RecoverKnownPeersConfig {};
struct ReconnectToEpochPeersConfig {};
struct GasPriceIncreaseConfig {};
struct VoteInactiveNodeConfig {};

template <typename T>
struct TestParameters;

template <>
struct TestParameters<DefaultTestConfig> {
  static InProcessDeploymentParameters GetParameters() {
    return GetTestParameters();
  }
};

template <>
struct TestParameters<FastEpochConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    params.chain_parameters.protocol_parameters.ledger_blocks_per_epoch = 16;
    params.chain_parameters.protocol_parameters.ledger_block_commit_delay = 4;
    return params;
  }
};

template <>
struct TestParameters<BLSConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    params.use_bls_flow = true;
    params.chain_parameters.protocol_parameters.allow_transaction_batches = true;
    params.chain_parameters.local_parameters.cuthbert_parameters.enabled = false;
    return params;
  }
};

template <>
struct TestParameters<NodesNotInCommitteeConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    params.num_nodes_to_not_register_for_committee = 3;
    return params;
  }
};

template <>
struct TestParameters<ResumeNodeConfig> {
  static InProcessDeploymentParameters GetParameters() {
    return GetTestParameters();
  }

  static bool RequiresResumption() {
    return true;
  }
};

template <>
struct TestParameters<ResumeFromOldHistoryConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    params.chain_parameters.protocol_parameters.storage_database_protocol_parameters
        .protocol_temporary_min_age_in_epochs = std::numeric_limits<EpochNumber>::max();
    return params;
  }

  static bool RequiresResumption() {
    return true;
  }
};

template <>
struct TestParameters<NoHistoryGapsConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    params.chain_parameters.local_parameters.bootstrap_parameters.no_history_gaps = true;
    params.chain_parameters.local_parameters.num_epochs_to_run_pbft_networks = 4;
    params.chain_parameters.protocol_parameters.storage_database_protocol_parameters
        .protocol_temporary_min_age_in_epochs = 1000;
    return params;
  }
};

template <>
struct TestParameters<RecoverKnownPeersConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    params.num_nodes = 4;
    return params;
  }
};

template <>
struct TestParameters<ReconnectToEpochPeersConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    params.num_nodes = 2;
    params.set_valid_seed_peer = false;  // Force epoch-based peer discovery
    return params;
  }
};

template <>
struct TestParameters<GasPriceIncreaseConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    // Set a tiny doubling interval to make sure the nodes end up voting for an increased gas price.
    params.chain_parameters.local_parameters.gas_price_voting_parameters
        .gas_price_vote_doubling_interval = std::chrono::microseconds(1);
    // Enable dynamic pricing.
    params.chain_parameters.protocol_parameters.ForEachVersionedParameters(
        [](VersionedProtocolParameters& versioned_parameters) {
          versioned_parameters.enable_dynamic_gas_price = true;
        });
    return params;
  }
};

template <>
struct TestParameters<VoteInactiveNodeConfig> {
  static InProcessDeploymentParameters GetParameters() {
    InProcessDeploymentParameters params = GetTestParameters();
    // Set a fast check interval and inactive threshold for a quicker test.
    params.chain_parameters.local_parameters.max_peer_liveness_timeout =
        std::chrono::milliseconds(500);
    params.chain_parameters.local_parameters.peer_liveness_report_interval =
        std::chrono::milliseconds(500);
    // And increase the rate of consensus heartbeats as these are what determine liveness.
    params.chain_parameters.local_parameters.consensus_manager_heartbeat_interval =
        std::chrono::milliseconds(100);
    return params;
  }
};

template <typename, typename = std::void_t<>>
struct RequiresResumption : std::false_type {};

template <typename T>
struct RequiresResumption<T, std::void_t<decltype(std::declval<T>().RequiresResumption())>>
: std::true_type {};

template <typename T>
inline constexpr bool RequiresResumption_v = RequiresResumption<T>::value;

MATCHER(OptionalHashEq, "") {
  if (!std::get<0>(arg) || !std::get<1>(arg)) {
    return true;
  }
  return *std::get<0>(arg) == *std::get<1>(arg);
}

void TestContains(const std::vector<Optional<Hash>>& left,
                  const std::vector<Optional<Hash>>& right) {
  ASSERT_TRUE(left.size() <= right.size());
  std::vector<Optional<Hash>> expected = {std::begin(right), std::begin(right) + left.size()};
  EXPECT_THAT(left, ::testing::Pointwise(OptionalHashEq(), expected));
}

template <typename Config>
struct NodeTestFixture : public ::testing::Test {
  using ConfigType = Config;

  std::unique_ptr<InProcessDeployment> deployment;
  InProcessDeploymentResumeData resume_data;

  void SetUp() override {
    Reconfigure([](InProcessDeploymentParameters& parameters) {});
  }

  void TearDown() override {
    deployment.reset();
  }

  template <typename Functor>
  void Reconfigure(Functor&& f) {
    InProcessDeploymentParameters parameters = TestParameters<Config>::GetParameters();
    if constexpr (RequiresResumption_v<ConfigType>) {
      parameters.resume_data = resume_data;
    }
    f(parameters);
    deployment.reset();
    deployment = std::make_unique<InProcessDeployment>(parameters);
  }

  void TickUntil(std::function<bool()> predicate) {
    while (!predicate()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
  }

  void WaitForTransactions() {
    TickUntil([&] { return deployment->IsAtLeastOneTransactionSentEach(); });
    spdlog::info("All nodes have successfully executed at least one transaction.");
  }

  void WaitUntilEpoch(EpochNumber target_epoch) {
    TickUntil([&] { return deployment->GetSlowestNodesEpoch() >= target_epoch; });
    spdlog::info("All nodes have reached epoch {}", target_epoch);
  }

  void WaitUntilCommitteeSize(std::size_t committee_size) {
    TickUntil([&] {
      EpochNumber current_epoch_number = deployment->GetSlowestNodesEpoch();
      EpochData current_epoch_data =
          deployment->peers[0].node->GetEpochManager().GetEpoch(current_epoch_number);
      return current_epoch_data.GetCommitteeSize() == committee_size;
    });
    spdlog::info("All peers have caught up epoch");
  }

  std::tuple<EpochNumber, LedgerBlockNumber, std::uint64_t> GetSlowestNodeInfo() const {
    const auto& protocol_params = deployment->parameters.chain_parameters.protocol_parameters;
    LedgerBlockNumber current_block_number = deployment->GetSlowestNodesBlockNumber();
    EpochNumber current_epoch_number = protocol_params.GetBlockEpochNumber(current_block_number);
    std::uint64_t index_in_epoch = protocol_params.GetBlockIndexInEpoch(current_block_number);
    return std::make_tuple(current_epoch_number, current_block_number, index_in_epoch);
  }

  void WaitUntilBlockInEpoch(EpochNumber target_epoch, std::uint64_t target_block_index) {
    TickUntil([&] {
      const auto& protocol_params = deployment->parameters.chain_parameters.protocol_parameters;
      LedgerBlockNumber current_block_number = deployment->GetSlowestNodesBlockNumber();
      EpochNumber current_epoch_number = protocol_params.GetBlockEpochNumber(current_block_number);
      std::uint64_t current_block_index =
          protocol_params.GetBlockIndexInEpoch(current_block_number);

      return current_epoch_number > target_epoch ||
          (current_epoch_number == target_epoch && current_block_index >= target_block_index);
    });
    spdlog::info("All nodes have reached epoch {}", target_epoch);
  }

  void ValidateLedgerConsistency() {
    auto reference_blocks = deployment->GetAllCommittedBlocks(0);
    for (std::size_t i = 1; i < deployment->parameters.num_nodes; ++i) {
      auto node_blocks = deployment->GetAllCommittedBlocks(i);
      ASSERT_EQ(reference_blocks, node_blocks) << "Ledger mismatch at node " << i;
    }
  }

  void StopAndWaitUntilEpoch(std::size_t node_index, EpochNumber target_epoch) {
    deployment->StopNode(node_index);
    WaitUntilEpoch(target_epoch);
  }

  void StartAndWaitUntilEpoch(std::size_t node_index, EpochNumber target_epoch) {
    deployment->StartNode(node_index);
    WaitUntilEpoch(target_epoch);
  }

  void RestartAllNodesWithoutConnections() {
    for (std::size_t i = 0; i < deployment->parameters.num_nodes; ++i) {
      deployment->StopNode(i);
      deployment->StartNode(i, false);  // Do not auto-connect to peers
    }
  }

  void RestartNodeWithoutPeers(std::size_t node_index) {
    deployment->StopNode(node_index);

    // Clear node's peer list storage
    DeleteFileOrDirectory(deployment->peers[node_index].database_directory);

    // Restart node without connecting to known peers
    deployment->StartNode(node_index, false);
  }

  constexpr bool requiresResumption() {
    if constexpr (RequiresResumption_v<Config>) {
      return true;
    }
    return false;
  }

  void SaveResumeData() {
    resume_data = deployment->GetResumeData();
  }

  void RestoreFromResumeData() {
    InProcessDeploymentParameters parameters = TestParameters<Config>::GetParameters();
    if (!resume_data.storage_database_directories.empty()) {
      parameters.resume_data = resume_data;
    }
    deployment.reset();
    deployment = std::make_unique<InProcessDeployment>(parameters);
  }
};

// The "node_test_limited" build defines this macro.
#ifdef ONLY_SINGLE_NODE_TEST
using TestTypes = ::testing::Types<DefaultTestConfig>;
#else
using TestTypes = ::testing::Types<DefaultTestConfig, BLSConfig, NodesNotInCommitteeConfig>;
#endif

TYPED_TEST_SUITE(NodeTestFixture, TestTypes);

TYPED_TEST(NodeTestFixture, NodeTransactionTest) {
  this->WaitForTransactions();
}

#ifndef ONLY_SINGLE_NODE_TEST

using ResumeNodeTest = NodeTestFixture<ResumeNodeConfig>;
TEST_F(ResumeNodeTest, ResumeNodes) {
  // In this test, we start a chain with 4 nodes, then wait until it properly starts, then shut all
  // nodes down, and start them back up again. We then assert that the nodes successfully resume,
  // and that the resumed blockchain extends the first run's chain.

  std::vector<std::vector<Optional<Hash>>> ledger_blocks_from_run;

  for (std::uint8_t i = 0; i < 2; ++i) {
    this->RestoreFromResumeData();
    this->WaitForTransactions();
    std::uint64_t target_index_in_epoch =
        this->deployment->parameters.chain_parameters.protocol_parameters.ledger_blocks_per_epoch /
        2;
    auto [current_epoch, current_block_number, index_in_epoch] = this->GetSlowestNodeInfo();
    this->WaitUntilBlockInEpoch(current_epoch, target_index_in_epoch);
    ledger_blocks_from_run.emplace_back(this->deployment->GetAllCommittedBlocks(0));
    this->SaveResumeData();
  }

  TestContains(ledger_blocks_from_run[0], ledger_blocks_from_run[1]);
}

using ResumeFromOldHistoryTest = NodeTestFixture<ResumeFromOldHistoryConfig>;
TEST_F(ResumeFromOldHistoryTest, ResumeNodeFromOldHistory) {
  // In this test, we start a chain with 4 nodes, then wait until it properly starts, then stop one
  // of the nodes. The other nodes then progress a number of epochs, until past the point the first
  // node would be able to catch up.
  //
  // We then shut all nodes down, and resume them again. The node which was shut down early should
  // then be able to catch up with the rest of the network using finalised PBFT network receipts.

  std::vector<Optional<Hash>> ledger_blocks_before_resume;

  {
    this->Reconfigure([](InProcessDeploymentParameters& parameters) {
      parameters.chain_parameters.protocol_parameters.storage_database_protocol_parameters
          .protocol_temporary_min_age_in_epochs = std::numeric_limits<EpochNumber>::max();
    });
    RELEASE_ASSERT(this->deployment->peers.size() == 4);
    this->WaitForTransactions();
    this->WaitUntilCommitteeSize(4);

    // Stop one node
    this->deployment->StopNode(3);

    // And tick until we are at `current_epoch_number + num_epochs_to_run_pbft_networks + 1`, so
    // that the stopped node will not be able to catch up when it is resumed.
    EpochNumber current_epoch = this->deployment->GetSlowestNodesEpoch();
    EpochNumber target_epoch = current_epoch +
        this->deployment->parameters.chain_parameters.local_parameters
            .num_epochs_to_run_pbft_networks +
        1;

    this->WaitUntilEpoch(target_epoch);

    ledger_blocks_before_resume = this->deployment->GetAllCommittedBlocks(0);
    this->SaveResumeData();
  }

  {
    this->Reconfigure([](InProcessDeploymentParameters& parameters) {});
    this->RestoreFromResumeData();
    this->WaitForTransactions();

    std::vector<Optional<Hash>> ledger_blocks_after_resume =
        this->deployment->GetAllCommittedBlocks(0);
    TestContains(ledger_blocks_before_resume, ledger_blocks_after_resume);
  }
}

using NoHistoryGapsTest = NodeTestFixture<NoHistoryGapsConfig>;
TEST_F(NoHistoryGapsTest, NoHistoryGaps) {
  this->StopAndWaitUntilEpoch(3, 3);
  this->StartAndWaitUntilEpoch(3, 6);
  this->StopAndWaitUntilEpoch(3, 12);
  this->StartAndWaitUntilEpoch(3, 15);

  // Verify no history gaps
  std::uint64_t required_block_count =
      this->deployment->parameters.chain_parameters.protocol_parameters.ledger_blocks_per_epoch *
      15;

  for (std::size_t node_index = 0; node_index < 4; node_index++) {
    auto committed_chain = this->deployment->GetAllCommittedBlocks(node_index);
    ASSERT_GE(committed_chain.size(), required_block_count);
    for (std::size_t i = 0; i < required_block_count; i++) {
      ASSERT_TRUE(committed_chain[i])
          << "History gap detected at node " << node_index << " block " << i;
    }
  }
}

using RecoverKnownPeersTest = NodeTestFixture<RecoverKnownPeersConfig>;
TEST_F(RecoverKnownPeersTest, RecoverKnownPeers) {
  static constexpr std::size_t kNumNodes = 4;

  this->WaitForTransactions();
  this->WaitUntilCommitteeSize(kNumNodes);

  const EpochNumber pre_restart_epoch = this->deployment->GetSlowestNodesEpoch();
  spdlog::info("All peers are in epoch {}", pre_restart_epoch);

  this->RestartAllNodesWithoutConnections();
  this->WaitUntilEpoch(pre_restart_epoch + 1);
}

using ReconnectToEpochPeersTest = NodeTestFixture<ReconnectToEpochPeersConfig>;
TEST_F(ReconnectToEpochPeersTest, ReconnectToEpochPeers) {
  // We run this test with two nodes, to force both nodes to need to be in every epoch as soon as
  // they are both in any epoch.
  static constexpr std::size_t kNumNodes = 2;

  // Ensure all nodes have been in an epoch for at least two epochs
  this->WaitForTransactions();
  this->WaitUntilCommitteeSize(kNumNodes);

  const EpochNumber pre_restart_epoch = this->deployment->GetSlowestNodesEpoch();
  spdlog::info("All peers are in epoch {}", pre_restart_epoch);

  // Restart node 0 without known peers
  this->RestartNodeWithoutPeers(0);

  // Ensure nodes reconnect and continue progressing
  this->WaitUntilEpoch(pre_restart_epoch + 1);
}

using GasPriceIncreaseTest = NodeTestFixture<GasPriceIncreaseConfig>;
TEST_F(GasPriceIncreaseTest, GasPriceIncrease) {
  // Wait for all nodes to have sent a transaction.
  this->WaitForTransactions();

  // Then wait for all nodes to be in the committee.
  this->WaitUntilCommitteeSize(4);

  // Then wait for the gas price to have increased on a block.
  this->TickUntil([&] {
    Optional<LedgerBlock> latest_block = this->deployment->GetLatestCommittedBlock(0);
    return latest_block &&
        latest_block->execution_block.execution_gas_price.value_checked() >
        this->deployment->parameters.chain_parameters.protocol_parameters
            .GetLatestVersionedParameters()
            .base_execution_gas_price;
  });
}

using VoteInactiveNodeTest = NodeTestFixture<VoteInactiveNodeConfig>;
TEST_F(VoteInactiveNodeTest, VoteInactiveNode) {
  // Wait for all nodes to have sent a transaction.
  this->WaitForTransactions();

  // Then stop the last node.
  this->deployment->StopNode(3);

  // Then wait for that node to be removed from the committee.
  this->WaitUntilCommitteeSize(3);
}

#endif