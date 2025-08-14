#include "somnia/consensus/consensus_peer_liveness_manager.h"

#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

struct ConsensusPeerLivenessManagerTest : ::testing::Test {
  ChainParameters chain_parameters = [&] {
    ChainParameters parameters;
    parameters.local_parameters.max_peer_liveness_timeout = std::chrono::seconds(1);
    parameters.local_parameters.peer_liveness_report_interval = std::chrono::seconds(0);
    return parameters;
  }();
  std::vector<EpochNode> epoch_nodes = TestUserSet::CreateNonRandomUserSet(0, 3).GetNodes();
  Address our_address = epoch_nodes[0].public_keys.GetAddress();
  ConsensusPeerLivenessManager peer_liveness_manager{chain_parameters, our_address};

  std::vector<Address> invalid_addresses = {
      HexStringToAddress("0x1111111111111111111111111111111111111111"),
  };

  EpochData epoch_data{1, epoch_nodes, invalid_addresses};

  ConsensusPeerLivenessManagerTest() {
    peer_liveness_manager.EpochStarted(epoch_data);
  }
};

TEST_F(ConsensusPeerLivenessManagerTest, OtherTwoAreInactiveSoTheProblemIsWithUs) {
  // sleep for 1 seconds to ensure that the other two nodes are inactive.
  std::this_thread::sleep_for(std::chrono::seconds(1));

  auto inactive_nodes = peer_liveness_manager.CollectInactiveVotes();
  EXPECT_EQ(inactive_nodes.size(), 0);
}

TEST_F(ConsensusPeerLivenessManagerTest, TickedNodeIsActive) {
  // sleep for 1 seconds to ensure that the other two nodes are inactive.
  std::this_thread::sleep_for(std::chrono::seconds(1));

  peer_liveness_manager.ReceivedLivenessMessage(1, epoch_nodes[1].public_keys.GetAddress());
  auto inactive_nodes = peer_liveness_manager.CollectInactiveVotes();
  EXPECT_FALSE(inactive_nodes.empty());
  EXPECT_EQ(inactive_nodes.size(), 2);

  // check that the inactive nodes do not include our_address
  EXPECT_FALSE(std::ranges::any_of(inactive_nodes,
                                   [&](const Address& address) { return address == our_address; }));

  // check that the inactive nodes do not include ticked node
  EXPECT_FALSE(std::ranges::any_of(inactive_nodes, [&](const Address& address) {
    return address == epoch_nodes[1].public_keys.GetAddress();
  }));
}

TEST_F(ConsensusPeerLivenessManagerTest, WhenAllNodesAreTickedOnlyInvalidNodesAreInactive) {
  // sleep for 1 millisecond to ensure that the other two nodes are inactive.
  std::this_thread::sleep_for(std::chrono::milliseconds(1));

  peer_liveness_manager.ReceivedLivenessMessage(1, epoch_nodes[1].public_keys.GetAddress());
  peer_liveness_manager.ReceivedLivenessMessage(1, epoch_nodes[2].public_keys.GetAddress());
  auto inactive_nodes = peer_liveness_manager.CollectInactiveVotes();
  EXPECT_FALSE(inactive_nodes.empty());
  EXPECT_EQ(inactive_nodes.size(), 1);

  // check that the inactive nodes include invalid node
  EXPECT_EQ(inactive_nodes[0], invalid_addresses[0]);
}
