#include "somnia/test/in_process_deployment.h"

namespace somnia {

// Fluffy is a local chaos test which runs four nodes, and randomly stops, starts, and wipes the
// storage of those nodes. It ensures that the blockchain still makes progress given this chaos, and
// that all nodes are committing the exact same blocks.
//
// Fluffy is also my cat, who is the most chaotic being in existence, hence the name.
struct Fluffy {
  // If the chain is stalled for this amount of time, the run will time out.
  static constexpr auto kStalledTimeout = std::chrono::minutes(60);

  // If the chain is stalled for this amount of time, the harness will stop fuzzing random ops and
  // connect all nodes, until it is unstalled.
  static constexpr auto kStalledTimeToConnectAllNodes = std::chrono::seconds(20);

  Fluffy(std::size_t seed) : seed{seed}, generator{seed} {
    spdlog::info("Fluffy: run with seed {}", seed);
    MoveToState(State::WAITING_FOR_FULL_EPOCH);
  }

  void Run() {
    auto start_time = RealClock::now();
    while (true) {
      // Update the committed chains from each node.
      UpdateCommittedBlockchain();

      if (current_state == State::WAITING_FOR_FULL_EPOCH) {
        // See if we should start fuzzing.
        if (deployment.GetEpochSize(deployment.GetSlowestNodesEpoch()) == deployment.peers.size()) {
          spdlog::info("Fluffy: all nodes have joined epoch, starting to fuzz.");

          // Pick a target block.
          target_block_number =
              deployment.GetFastestNodesBlockNumber() + target_block_dist(generator);
          spdlog::info("Fluffy: starting to fuzz, trying to reach block {}.", *target_block_number);

          // Start fuzzing.
          MoveToState(State::RUNNING_WITH_FUZZER);
        }
      }

      if (current_state == State::RUNNING_WITH_FUZZER) {
        // See if we should run a random op.
        if (RealClock::now() >= next_op_time) {
          RunRandomOp();

          // Then pick the next op time.
          std::uint64_t next_op_interval = next_op_time_dist_ms(generator);
          spdlog::info("Fluffy: scheduling op for {} ms", next_op_interval);
          next_op_time = RealClock::now() + std::chrono::milliseconds(next_op_interval);
        }

        // See if we should enter the stalled state.
        if (RealClock::now() - time_of_last_committed_block > kStalledTimeToConnectAllNodes) {
          spdlog::info("Fluffy: run has stalled. Connecting all nodes");

          // Move to the stalled state.
          MoveToState(State::STALLED);

          // And leave all nodes running.
          for (std::size_t node_index = 0; node_index < deployment.peers.size(); node_index++) {
            if (!deployment.peers[node_index].node) {
              deployment.StartNode(node_index);
            }
          }
        }
      }

      if (current_state == State::STALLED) {
        // See if we are no longer stalled.
        if (RealClock::now() - time_of_last_committed_block < kStalledTimeToConnectAllNodes) {
          spdlog::info("Fluffy: no longer stalled, moving back to fuzzing");
          MoveToState(State::RUNNING_WITH_FUZZER);
        }
      }

      // See if we have progressed enough.
      if (target_block_number && deployment.GetSlowestNodesBlockNumber() >= *target_block_number) {
        spdlog::info("Fluffy: All nodes have reached block {} in {} seconds. Finished.",
                     target_block_number, DurationToDoubleSeconds(RealClock::now() - start_time));
        return;
      }

      // See if we have timed out.
      if (target_block_number &&
          RealClock::now() - time_of_last_committed_block > kStalledTimeout) {
        spdlog::critical(
            "Fluffy: Timed out reaching block {} in {} seconds on seed {}. This is fatal.",
            *target_block_number, DurationToDoubleSeconds(RealClock::now() - start_time), seed);
        RELEASE_ASSERT(false);
      }

      // See if we should log progress.
      if (RealClock::now() >= next_log_time) {
        EpochNumber epoch_number = deployment.GetFastestNodesEpoch();
        Optional<EpochData> current_epoch = deployment.GetEpoch(epoch_number);
        spdlog::info("Fluffy: {} nodes in current epoch {}",
                     current_epoch ? current_epoch->GetCommitteeSize() : 0, epoch_number);
        for (std::size_t node_index = 0; node_index < deployment.peers.size(); node_index++) {
          auto node_committed_chain = deployment.GetAllCommittedBlocks(node_index);
          spdlog::info("Fluffy: Node {} has committed {} blocks. Is in epoch {}: {}", node_index,
                       node_committed_chain.size(), epoch_number,
                       current_epoch ? current_epoch->IsInCommittee(
                                           deployment.peers[node_index].user->address)
                                     : false);
        }

        next_log_time = RealClock::now() + std::chrono::seconds(5);
      }

      // Sleep so we don't hot loop.
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }

private:
  // The fuzzer moves between states, depending on the progress of the chain.
  enum class State { WAITING_TO_START, WAITING_FOR_FULL_EPOCH, RUNNING_WITH_FUZZER, STALLED };

  // The fuzzer applies each op at random.
  enum class OpType {
    STOP_NODE = 0,
    START_NODE = 1,
    WIPE_NODE = 2,
    kNumValues = 3,
  };

  // We make starting a node twice as likely as stopping a node, so that we tend towards all
  // nodes being connected.
  std::array<std::size_t, static_cast<std::size_t>(OpType::kNumValues)> kOpWeights{100, 200, 100};

  std::uint64_t seed;
  InProcessDeploymentParameters parameters = [] {
    InProcessDeploymentParameters deployment_parameters;
    // Use an even stake for each node, so that we know 3 is a quorum.
    deployment_parameters.even_node_stake = true;
    return deployment_parameters;
  }();
  InProcessDeployment deployment{parameters};
  State current_state = State::WAITING_TO_START;
  RealClock::time_point next_op_time = RealClock::now();
  RealClock::time_point next_log_time = RealClock::now();
  Optional<LedgerBlockNumber> target_block_number;
  std::mt19937 generator;
  std::uniform_int_distribution<std::size_t> node_index_dist{0, parameters.num_nodes - 1};
  // We have to limit the number of nodes which we can wipe at any one time, as if we wiped
  // enough to reach a 2f + 1 quorum, those wiped nodes could legitimately create a fork of the
  // chain (which would fail our checks in UpdateCommittedBlockchain).
  //
  // For this reason, we only ever consider the first half of nodes for wiping, to guarantee we
  // never wipe enough for a quorum.
  std::uniform_int_distribution<std::size_t> node_index_to_wipe_dist{
      0, (parameters.num_nodes / 2) - 1};
  std::uniform_int_distribution<std::size_t> next_op_time_dist_ms{0, 10 * 1000};
  std::discrete_distribution<std::size_t> op_dist{kOpWeights.begin(), kOpWeights.end()};
  std::uniform_int_distribution<LedgerBlockNumber> target_block_dist{0, 4000};
  OrderedMap<LedgerBlockNumber, Hash> committed_blocks;
  RealClock::time_point time_of_last_committed_block = RealClock::now();

  void MoveToState(State state) {
    if (state == current_state) {
      return;
    }

    spdlog::info("Fluffy: moving from state {} to {}", current_state, state);
    current_state = state;
  }

  void RunRandomOp() {
    OpType op_type = static_cast<OpType>(op_dist(generator));
    spdlog::info("Fluffy: running op {}", op_type);
    switch (op_type) {
    case OpType::STOP_NODE: {
      // Loop until we find a node which is started.
      for (std::size_t i = 0; i < 128; i++) {
        std::size_t node_index = node_index_dist(generator);
        if (deployment.peers[node_index].node) {
          spdlog::info("Fluffy: Stopping node {}", node_index);

          deployment.StopNode(node_index);
          break;
        }
      }
      break;
    }
    case OpType::START_NODE: {
      // Loop until we find a node which is stopped.
      for (std::size_t i = 0; i < 128; i++) {
        std::size_t node_index = node_index_dist(generator);
        if (!deployment.peers[node_index].node) {
          spdlog::info("Fluffy: Starting node {}", node_index);

          deployment.StartNode(node_index);
          break;
        }
      }
      break;
    }
    case OpType::WIPE_NODE: {
      // Loop until we find a node which is started.
      for (std::size_t i = 0; i < 128; i++) {
        std::size_t node_index = node_index_to_wipe_dist(generator);
        if (deployment.peers[node_index].node) {
          spdlog::info("Fluffy: Wiping node {}", node_index);

          // Stop the node.
          deployment.StopNode(node_index);

          // Wipe the database state.
          DeleteFileOrDirectory(deployment.peers[node_index].database_directory);

          // And start the node again.
          deployment.StartNode(node_index);
          break;
        }
      }
      break;
    }
    default:
      RELEASE_ASSERT(false);
    }
  }

  void UpdateCommittedBlockchain() {
    // Load the committed chain from each node, and verify that they match what we expect.
    for (std::size_t node_index = 0; node_index < deployment.peers.size(); node_index++) {
      auto node_blockchain = deployment.GetAllCommittedBlocks(node_index);

      for (LedgerBlockNumber block_number = 0; block_number < node_blockchain.size();
           block_number++) {
        if (!node_blockchain[block_number]) {
          // This node has not locally committed this block (but skipped it due to restarting).
          continue;
        }

        if (!committed_blocks.count(block_number)) {
          // This is the first node to commit this block.
          committed_blocks.emplace(block_number, *node_blockchain[block_number]);
          time_of_last_committed_block = RealClock::now();
        }

        if (committed_blocks.at(block_number) != *node_blockchain[block_number]) {
          spdlog::critical("Mismatched block at index {}", block_number);
          RELEASE_ASSERT(false);
        }
      }
    }
  }
};

}  // namespace somnia

using namespace somnia;

int main() {
  Fluffy fluffy{0};
  fluffy.Run();
  return 0;
}