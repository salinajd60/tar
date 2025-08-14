#include "somnia/contracts/node_committee.h"

#include "genesis_deploy_contract.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include "staking_contract.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

std::vector<std::uint8_t> ExecuteTransaction(TransactionExecutor& transaction_executor,
                                             TransactionView transaction) {
  std::vector<std::uint8_t> output;
  TransactionExecutor::ExecutionParameters execution_parameters;
  execution_parameters.return_data = output;
  execution_parameters.privileged_execution = true;
  TransactionReceipt receipt;
  transaction_executor.ExecuteTransaction(transaction, receipt, execution_parameters);
  // This must succeed.
  RELEASE_ASSERT(receipt.status == TransactionStatus::SUCCESS);
  return output;
}

struct NodeCommitteeTest : public ::testing::Test {
  ChainParameters chain_parameters;
  VersionedProtocolParameters versioned_parameters;
  StorageDatabase storage_database{NewTestWorkDir("node_committee_test"), {}};
};

TEST_F(NodeCommitteeTest, NodeCommitteeTest) {
  WorldState world_state{{}};
  WorldStateModifier world_state_modifier{world_state};
  TransactionExecutor transaction_executor{this->chain_parameters, world_state};
  TestUserSet validator_set = TestUserSet::CreateNonRandomUserSet(0, 4);

  // Create the singleton state.
  SingletonKey singleton_key;
  world_state_modifier.singleton_state.CreateValue(singleton_key).value();

  // Get some reasonable timestamp so that the unstake logic works.
  ConsensusBlock consensus_block = {};
  consensus_block.timestamp = 1739997270000;
  world_state.chain_state.SetBlock(consensus_block,
                                   VersionedProtocolParameters{}.base_execution_gas_price);

  // Create a deployer account.
  Address deployer_address = AddressFromInt(10000);
  TestBalanceManager::SetBalance(
      **world_state_modifier.GetOrCreateAccountHandleView(deployer_address), uint256(1) << 200);

  // Create each of the validator accounts.
  for (const auto& validator : validator_set) {
    TestBalanceManager::SetBalance(
        **world_state_modifier.GetOrCreateAccountHandleView(validator.address), uint256(1) << 200);
  }

  // Create the zero account, as its used during genesis deployment.
  Address zero_address = ZeroAddress();
  TestBalanceManager::SetBalance(**world_state_modifier.GetOrCreateAccountHandleView(zero_address),
                                 uint256(1) << 200);

  // Deploy the enshrined contracts using the genesis deployer contract.
  GenesisDeployContract::DeployAtGenesis(transaction_executor);

  // And add the validators to the genesis committee.
  for (const auto& validator : validator_set) {
    GenesisDeployContract::AddNodeToGenesisCommittee(transaction_executor, validator.address,
                                                     *validator.public_keys);
  }

  // These will have been added to the FUTURE epoch, so move forwards two epochs to make the genesis
  // epoch the CURRENT epoch, finalising each FUTURE epoch before we move to the next one.
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));

  // Then get the node committee for CURRENT and NEXT, and expect them to match our validators and
  // have the expected voting share for equal stake.
  for (auto epoch_status :
       {NodeCommitteeContract::EpochStatus::CURRENT, NodeCommitteeContract::EpochStatus::NEXT}) {
    // Load the nodes from the node committee contract.
    auto finalised_nodes =
        NodeCommitteeContract::GetFinalisedNodes(transaction_executor, epoch_status);
    ASSERT_EQ(finalised_nodes.epoch_nodes.size(), validator_set.test_users.size());
    UnorderedMap<Address, EpochNode> nodes_map;
    for (const auto& node : finalised_nodes.epoch_nodes) {
      nodes_map.emplace(node.public_keys.GetAddress(), node);
    }

    // And check they match our validators.
    for (const auto& validator : validator_set) {
      ASSERT_TRUE(nodes_map.contains(validator.address));
      const auto& node = nodes_map.at(validator.address);
      ASSERT_EQ(node.public_keys, *validator.public_keys);
      ASSERT_GT(node.num_votes, kTotalCommitteeVotes / 4 - 10);
      ASSERT_LT(node.num_votes, kTotalCommitteeVotes / 4 + 10);
    }
  }

  // Get the current gas price. This should be the base fee as no validators have voted yet.
  ASSERT_EQ(NodeCommitteeContract::GetCurrentGasPrice(versioned_parameters, transaction_executor),
            versioned_parameters.base_execution_gas_price);

  // Then submit a gas price vote from one node, at a large value.
  ExecuteTransaction(transaction_executor,
                     NodeCommitteeContract::CreateGasPriceVoteTransaction(
                         validator_set[0].address, NanoSomi(100), std::chrono::seconds(60)));

  // The gas price should not be impacted as this is not a majority share.
  ASSERT_EQ(NodeCommitteeContract::GetCurrentGasPrice(versioned_parameters, transaction_executor),
            versioned_parameters.base_execution_gas_price);

  // Then submit smaller gas price votes from the other three validators.
  for (std::size_t i = 1; i < 4; i++) {
    ExecuteTransaction(transaction_executor,
                       NodeCommitteeContract::CreateGasPriceVoteTransaction(
                           validator_set[i].address, NanoSomi(50), std::chrono::seconds(60)));
  }

  // This should now be the current gas price.
  ASSERT_EQ(NodeCommitteeContract::GetCurrentGasPrice(versioned_parameters, transaction_executor),
            NanoSomi(50));

  // And grant the DEVELOPMENT_ADMIN role to an arbitrary address, using the zero account.
  TestBalanceManager::SetBalance(
      **world_state_modifier.GetOrCreateAccountHandleView(StakingContract::kDeveloperAdminAddress),
      uint256(1) << 200);
  ExecuteTransaction(
      transaction_executor,
      StakingContract::CreateGrantRoleTransaction(
          ZeroAddress(), StakingContract::kDeveloperAdminAddress, "DEVELOPMENT_ADMIN"));

  // Then let that new account add another node to the validator set "at runtime".
  TestUser new_validator = TestUser::CreateNonRandomUser(100000);
  TestBalanceManager::SetBalance(
      **world_state_modifier.GetOrCreateAccountHandleView(new_validator.address),
      uint256(1) << 200);
  ExecuteTransaction(transaction_executor,
                     StakingContract::CreateStakeAndAddValidatorToCommitteeTransaction(
                         *new_validator.public_keys));

  // And grant that validator the STAKER_ROLE so that it can leave the committee by itself.
  ExecuteTransaction(
      transaction_executor,
      StakingContract::CreateGrantRoleTransaction(StakingContract::kDeveloperAdminAddress,
                                                  new_validator.address, "STAKER_ROLE"));

  // Rotate the epochs again, to get this node.
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));

  // This node should now be in the current and next epoch.
  for (auto epoch_status :
       {NodeCommitteeContract::EpochStatus::CURRENT, NodeCommitteeContract::EpochStatus::NEXT}) {
    // Load the nodes from the node committee contract.
    auto finalised_nodes =
        NodeCommitteeContract::GetFinalisedNodes(transaction_executor, epoch_status);
    ASSERT_EQ(finalised_nodes.epoch_nodes.size(), validator_set.test_users.size() + 1);
    UnorderedMap<Address, EpochNode> nodes_map;
    for (const auto& node : finalised_nodes.epoch_nodes) {
      nodes_map.emplace(node.public_keys.GetAddress(), node);
    }

    // The new validator must be in this map.
    ASSERT_TRUE(nodes_map.contains(new_validator.address));
    const auto& node = nodes_map.at(new_validator.address);
    ASSERT_EQ(node.public_keys, *new_validator.public_keys);
    ASSERT_GT(node.num_votes, kTotalCommitteeVotes / 5 - 10);
    ASSERT_LT(node.num_votes, kTotalCommitteeVotes / 5 + 10);
  }

  // Allow the added validator to leave without waiting for the unstake period.
  ExecuteTransaction(
      transaction_executor,
      StakingContract::CreateEmergencyUnstakeRequestTransaction(new_validator.address));

  // Then ask the validator to leave the current FUTURE epoch.
  ExecuteTransaction(transaction_executor,
                     StakingContract::CreateLeaveCommitteeTransaction(new_validator.address));

  // Rotate the epochs again, to get to the epoch where the validator has left.
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));

  // This node should now not be in the current and next epoch.
  for (auto epoch_status :
       {NodeCommitteeContract::EpochStatus::CURRENT, NodeCommitteeContract::EpochStatus::NEXT}) {
    // Load the nodes from the node committee contract.
    auto finalised_nodes =
        NodeCommitteeContract::GetFinalisedNodes(transaction_executor, epoch_status);
    ASSERT_EQ(finalised_nodes.epoch_nodes.size(), validator_set.test_users.size());
    UnorderedMap<Address, EpochNode> nodes_map;
    for (const auto& node : finalised_nodes.epoch_nodes) {
      nodes_map.emplace(node.public_keys.GetAddress(), node);
    }

    // The new validator must not be in this map.
    ASSERT_FALSE(nodes_map.contains(new_validator.address));
  }

  // Then ask the validator to rejoin the current FUTURE epoch.
  ExecuteTransaction(transaction_executor,
                     StakingContract::CreateRejoinCommitteeTransaction(*new_validator.public_keys));

  // Rotate the epochs again, to get to the epoch where the validator has rejoined.
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));

  // This node should now be in the current and next epoch.
  for (auto epoch_status :
       {NodeCommitteeContract::EpochStatus::CURRENT, NodeCommitteeContract::EpochStatus::NEXT}) {
    // Load the nodes from the node committee contract.
    auto finalised_nodes =
        NodeCommitteeContract::GetFinalisedNodes(transaction_executor, epoch_status);
    ASSERT_EQ(finalised_nodes.epoch_nodes.size(), validator_set.test_users.size() + 1);
    UnorderedMap<Address, EpochNode> nodes_map;
    for (const auto& node : finalised_nodes.epoch_nodes) {
      nodes_map.emplace(node.public_keys.GetAddress(), node);
    }

    // The new validator must be in this map.
    ASSERT_TRUE(nodes_map.contains(new_validator.address));
    const auto& node = nodes_map.at(new_validator.address);
    ASSERT_EQ(node.public_keys, *new_validator.public_keys);
    ASSERT_GT(node.num_votes, kTotalCommitteeVotes / 5 - 10);
    ASSERT_LT(node.num_votes, kTotalCommitteeVotes / 5 + 10);
  }

  // Submit inactive votes for the new validator from all four original validator.
  for (std::size_t i = 0; i < 4; i++) {
    ExecuteTransaction(
        transaction_executor,
        NodeCommitteeContract::CreateVoteInactiveNodesTransaction(
            validator_set[i].address, {new_validator.address}, std::chrono::seconds(60)));
  }

  // Rotate the epochs again, to get to the epoch where the new validator has been voted inactive.
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));

  // The new validator should no longer be in either epoch.
  for (auto epoch_status :
       {NodeCommitteeContract::EpochStatus::CURRENT, NodeCommitteeContract::EpochStatus::NEXT}) {
    // Load the nodes from the node committee contract.
    auto finalised_nodes =
        NodeCommitteeContract::GetFinalisedNodes(transaction_executor, epoch_status);
    UnorderedMap<Address, EpochNode> nodes_map;
    for (const auto& node : finalised_nodes.epoch_nodes) {
      nodes_map.emplace(node.public_keys.GetAddress(), node);
    }

    // The new validator must not be in this map.
    ASSERT_FALSE(nodes_map.contains(new_validator.address));

    // And all other validators should be.
    ASSERT_EQ(finalised_nodes.epoch_nodes.size(), 4);
  }

  // Submit inactive votes for all remaining validators, from all remaining validators.
  for (std::size_t i = 0; i < 4; i++) {
    for (std::size_t j = 0; j < 4; j++) {
      ExecuteTransaction(
          transaction_executor,
          NodeCommitteeContract::CreateVoteInactiveNodesTransaction(
              validator_set[i].address, {validator_set[j].address}, std::chrono::seconds(60)));
    }
  }

  // Rotate the epochs again.
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));
  ALLOW_UNUSED(NodeCommitteeContract::FinaliseEpoch(transaction_executor));
  ALLOW_UNUSED(NodeCommitteeContract::MoveToNextEpoch(transaction_executor, 0));

  for (auto epoch_status :
       {NodeCommitteeContract::EpochStatus::CURRENT, NodeCommitteeContract::EpochStatus::NEXT}) {
    // More than one node should remain.
    ASSERT_GE(NodeCommitteeContract::GetFinalisedNodes(transaction_executor, epoch_status)
                  .epoch_nodes.size(),
              1);
  }
}

template <typename T>
std::vector<T> GetStakes(std::size_t num_nodes) {
  std::vector<T> stakes;
  for (std::size_t i = 0; i < num_nodes; i++) {
    T stake;
    GenerateNonRandomBytes(i, {reinterpret_cast<std::uint8_t*>(&stake), sizeof(stake)});
    stakes.push_back(std::max<T>(stake, 1));  // Stake must be non-zero.
  }
  return stakes;
}

// Check that the vote allocation algorithm hits its target for total votes.
TEST_F(NodeCommitteeTest, VoteAllocation_Total) {
  const std::size_t num_nodes = 30;
  const std::vector<std::uint64_t> stakes = GetStakes<std::uint64_t>(num_nodes);
  std::uint64_t sum_of_votes = 0;

  AllocateVotesToNodeCommittee(
      num_nodes, [&](std::size_t node_index) { return stakes[node_index]; },
      [&](std::size_t node_index, std::uint64_t num_votes) { sum_of_votes += num_votes; });
  ASSERT_EQ(sum_of_votes, kTotalCommitteeVotes);
}

// Check that the vote allocation algorithm does an alright job of representing stakes.
TEST_F(NodeCommitteeTest, VoteAllocation_Fair) {
  const std::size_t num_nodes = 30;
  const std::vector<std::uint32_t> stakes =
      GetStakes<std::uint32_t>(num_nodes);  // 32-bit to avoid inaccuracy later
  const std::uint64_t total_stakes =
      std::accumulate(stakes.begin(), stakes.end(), (std::uint64_t)0u);

  AllocateVotesToNodeCommittee(
      num_nodes, [&](std::size_t node_index) { return stakes[node_index]; },
      [&](std::size_t node_index, std::uint64_t num_votes) {
        double ideal_num_votes = double(kTotalCommitteeVotes * stakes[node_index]) / total_stakes;
        ASSERT_NEAR(num_votes, ideal_num_votes, 1);
      });
}
