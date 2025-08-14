#pragma once

#include "somnia/load_tester/load_tester.h"
#include "somnia/node/node.h"
#include "somnia/parameters/parameters.h"
#include "somnia/test/common.h"
#include "somnia/transport/metrics_server.h"
#include "transaction_generators/erc20_token.h"
#include "transaction_generators/native_token.h"
#include "transaction_generators/uniswap.h"

using namespace somnia;

struct InProcessDeploymentResumeData {
  std::vector<std::filesystem::path> storage_database_directories;
};

struct InProcessDeploymentParameters {
  ChainParameters chain_parameters;
  GenesisState genesis_state;
  Optional<InProcessDeploymentResumeData> resume_data = std::nullopt;
  std::size_t num_nodes = 4;
  std::size_t num_nodes_to_not_register_for_committee = 0;
  std::size_t num_transactions_per_second_per_node = 100;
  std::size_t num_test_users = 100;
  std::uint16_t first_port = 8499;
  bool even_node_stake = false;
  bool run_debug_recorder = true;
  bool set_valid_seed_peer = true;
  bool use_bls_flow = false;
  Optional<std::string> test_user_set_file = std::nullopt;
};

// This is an in process deployment, used for testing.
struct InProcessDeployment {
  struct PeerData {
    std::size_t node_index;
    std::unique_ptr<TestUser> user;
    std::uint16_t protocol_port;
    std::uint16_t data_port;
    std::uint16_t api_http_port;
    std::uint16_t api_websocket_port;
    std::string database_directory;
    std::unique_ptr<Node> node;
    std::unique_ptr<TransactionGenerator> transaction_generator;
    std::unique_ptr<LoadTester> load_tester;
  };

  InProcessDeploymentParameters parameters;
  MetricsServer metrics_server{"0.0.0.0", parameters.first_port, std::nullopt, std::nullopt};
  TestUserSet test_user_set;
  std::vector<TestUserSet::Range> load_tester_sender_ranges;
  std::vector<PeerData> peers;
  MonotonicClock::time_point start_time = MonotonicClock::now();
  std::uint16_t next_port = parameters.first_port + 1;

  InProcessDeployment(const InProcessDeploymentParameters& in_parameters)
  : parameters{in_parameters} {
    if (parameters.test_user_set_file) {
      test_user_set = TestUserSet::LoadFromFile(*parameters.test_user_set_file);
    } else {
      test_user_set = TestUserSet::CreateNonRandomUserSet(1, in_parameters.num_test_users);
    }

    if (parameters.even_node_stake) {
      for (auto& user : test_user_set) {
        user.stake = 1;
      }
    }

    if (parameters.run_debug_recorder) {
      // Reset the ice debug recorder's in memory database.
      ice::IceDebugRecorder::ResetInMemoryDatabase();

      // Enable the debug recorder.
      parameters.chain_parameters.local_parameters.world_state_local_parameters.ForEachParameters(
          [](ice::IceLocalParameters& parameters) {
            parameters.enable_debug_recorder = true;
            parameters.write_debug_recorder_to_file = true;
          });
    }

    if (parameters.resume_data.has_value()) {
      RELEASE_ASSERT(parameters.resume_data->storage_database_directories.size() ==
                     parameters.num_nodes);
    }

    // Create the peers.
    for (std::size_t i = 0; i < parameters.num_nodes; i++) {
      PeerData peer_data;
      peer_data.node_index = i;
      peer_data.user = std::make_unique<TestUser>(test_user_set[i]);
      peer_data.protocol_port = next_port++;
      peer_data.data_port = next_port++;
      peer_data.api_http_port = next_port++;
      peer_data.api_websocket_port = next_port++;
      if (parameters.resume_data.has_value()) {
        peer_data.database_directory = parameters.resume_data->storage_database_directories[i];
      } else {
        peer_data.database_directory = NewTestWorkDir("local_deployment");
        // Remove the database directory, if it exists.
        if (PathExists(peer_data.database_directory)) {
          DeleteFileOrDirectory(peer_data.database_directory);
        }
      }
      peer_data.transaction_generator = std::make_unique<ERC20TransactionGenerator>();

      // And add the peer to the genesis state.
      parameters.genesis_state.accounts[peer_data.user->address].balance = uint256(1) << 200;

      peers.emplace_back(std::move(peer_data));
    }

    // Set the seed peer for all nodes to the first node.
    parameters.chain_parameters.local_parameters.seed_peer.peer_address = peers[0].user->address;
    if (parameters.set_valid_seed_peer) {
      parameters.chain_parameters.local_parameters.seed_peer.hostname = "127.0.0.1";
    } else {
      parameters.chain_parameters.local_parameters.seed_peer.hostname = "some_domain.invalid";
    }
    parameters.chain_parameters.local_parameters.seed_peer.protocol_port = peers[0].protocol_port;
    parameters.chain_parameters.local_parameters.seed_peer.data_port = peers[0].data_port;

    if (!parameters.resume_data) {
      // Create the genesis block, placing it into the first node's storage database path. We add
      // all nodes intended for the committee as genesis validators.
      std::vector<crypto::PublicKeys> genesis_validators;
      for (std::size_t i = 0; i < peers.size(); i++) {
        if (i < peers.size() - parameters.num_nodes_to_not_register_for_committee) {
          genesis_validators.emplace_back(*peers[i].user->public_keys);
        }
      }
      StorageDatabase storage_database{peers[0].database_directory, {}};
      parameters.genesis_state.accounts[ZeroAddress()].balance = uint256(1) << 200;
      GenesisBlockGenerator genesis_block_generator{parameters.chain_parameters, storage_database,
                                                    genesis_validators, parameters.genesis_state,
                                                    true};

      // And apply the transaction generator's state to the genesis state.
      peers[0].transaction_generator->ApplyGenesisState(test_user_set, genesis_block_generator);

      // And finalise the genesis block, which writes the block into the storage database.
      genesis_block_generator.Finalise();
    }

    // Split up the sender ranges.
    load_tester_sender_ranges =
        test_user_set.GetRange().SkipN(parameters.num_nodes).Split(peers.size());

    // Start each node.
    for (std::size_t i = 0; i < parameters.num_nodes; i++) {
      StartNode(i);
    }

    spdlog::info("InProcessDeployment setup with {} nodes", parameters.num_nodes);
  }

  ~InProcessDeployment() {
    // Destroy each of the nodes in parallel, as they take time to shut down their internal
    // threads, and it tests asynchronous shutdown.
    std::vector<std::thread> shutdown_threads;
    for (auto& peer : peers) {
      shutdown_threads.emplace_back([peer = &peer]() mutable { peer->node.reset(); });
    }
    for (auto& thread : shutdown_threads) {
      thread.join();
    }
  }

  InProcessDeploymentResumeData GetResumeData() const {
    InProcessDeploymentResumeData resume_data;

    // Get storage database directories
    for (const auto& peer : peers) {
      resume_data.storage_database_directories.emplace_back(peer.database_directory);
    }

    return resume_data;
  }

  void StartNode(std::size_t node_index, bool connect_to_other_peers = true) {
    PeerData& peer_data = peers[node_index];
    RELEASE_ASSERT(!peer_data.node);
    RELEASE_ASSERT(!peer_data.load_tester);

    // Create the node parameters.
    ChainParameters chain_parameters = parameters.chain_parameters;
    chain_parameters.local_parameters.storage_database_directory = peer_data.database_directory;
    chain_parameters.local_parameters.protocol_listen_port = peer_data.protocol_port;
    chain_parameters.local_parameters.data_listen_port = peer_data.data_port;
    chain_parameters.local_parameters.api_http_port = peer_data.api_http_port;
    chain_parameters.local_parameters.api_websocket_port = peer_data.api_websocket_port;
    chain_parameters.local_parameters.advertised_hostname = "127.0.0.1";

    // Create the node.
    peer_data.node = std::make_unique<Node>(chain_parameters, *peer_data.user->private_keys);

    // Create the load tester.
    LoadTester::Parameters load_tester_parameters;
    load_tester_parameters.chain_parameters = chain_parameters;
    load_tester_parameters.num_workers = 4;
    load_tester_parameters.num_transactions_per_second =
        parameters.num_transactions_per_second_per_node;
    load_tester_parameters.rpc_websocket_url =
        fmt::format("127.0.0.1:{}", peer_data.api_websocket_port);
    load_tester_parameters.use_bls_flow = parameters.use_bls_flow;
    peer_data.load_tester = std::make_unique<LoadTester>(
        load_tester_parameters, *peer_data.transaction_generator, test_user_set,
        test_user_set.TestUserSetFromRange(load_tester_sender_ranges[node_index]));

    // Connect to every other connected peer.
    if (connect_to_other_peers) {
      for (auto& other_peer : peers) {
        if (other_peer.node) {
          // Connect this peer to the connected peer.
          peer_data.node->ConnectToPeer(other_peer.user->address, "127.0.0.1",
                                        other_peer.protocol_port, other_peer.data_port);
        }
      }
    }

    // Connect the peer to itself.
    peer_data.node->ConnectToPeer(peer_data.user->address, "127.0.0.1", peer_data.protocol_port,
                                  peer_data.data_port);
    spdlog::info("Connected peer {}", AddressToHexString(peer_data.user->address));

    // Start the load tester.
    peer_data.load_tester->Start();
  }

  void StopNode(std::size_t node_index) {
    peers[node_index].load_tester.reset();
    peers[node_index].node.reset();
  }

  bool IsAtLeastOneTransactionSentEach() {
    for (const auto& peer : peers) {
      if (peer.load_tester->GetNumSuccessfullyExecutedTransactions() == 0) {
        return false;
      }
    }

    return true;
  }

  LedgerBlockNumber GetSlowestNodesBlockNumber() {
    Optional<LedgerBlockNumber> lowest_block_number;
    for (const auto& peer : peers) {
      if (!peer.node) {
        // This peer has been disconnected.
        continue;
      }

      auto& storage = peer.node->GetStorageDatabase();
      LedgerBlockNumber block;
      if (!storage.GetSmashData(
              StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), block)) {
        block = 0;
      }

      if (!lowest_block_number || block < *lowest_block_number) {
        lowest_block_number = block;
      }
    }

    return lowest_block_number.value_or(0);
  }

  LedgerBlockNumber GetFastestNodesBlockNumber() {
    Optional<LedgerBlockNumber> highest_block_number;
    for (const auto& peer : peers) {
      if (!peer.node) {
        // This peer has been disconnected.
        continue;
      }

      auto& storage = peer.node->GetStorageDatabase();
      LedgerBlockNumber block;
      if (!storage.GetSmashData(
              StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), block)) {
        block = 0;
      }

      if (!highest_block_number || block > *highest_block_number) {
        highest_block_number = block;
      }
    }

    return highest_block_number.value_or(0);
  }

  EpochNumber GetSlowestNodesEpoch() {
    LedgerBlockNumber block_number = GetSlowestNodesBlockNumber();
    return parameters.chain_parameters.protocol_parameters.GetBlockEpochNumber(block_number);
  }

  EpochNumber GetFastestNodesEpoch() {
    LedgerBlockNumber block_number = GetFastestNodesBlockNumber();
    return parameters.chain_parameters.protocol_parameters.GetBlockEpochNumber(block_number);
  }

  Optional<EpochData> GetEpoch(EpochNumber epoch_number) {
    // Find the first peer that has this epoch.
    for (const auto& peer : peers) {
      if (peer.node && peer.node->GetEpochManager().HasEpoch(epoch_number)) {
        return peer.node->GetEpochManager().GetEpoch(epoch_number);
      }
    }

    // No peer had this epoch.
    return std::nullopt;
  }

  std::size_t GetEpochSize(EpochNumber epoch_number) {
    return GetEpoch(epoch_number)
        .map([](const auto& epoch) { return epoch.GetCommitteeSize(); })
        .value_or(0);
  }

  bool IsEpochDone(const EpochNumber epoch_number) {
    // Get the block number of the slowest node.
    LedgerBlockNumber min_block_number = GetSlowestNodesBlockNumber();
    EpochNumber min_epoch_number =
        parameters.chain_parameters.protocol_parameters.GetBlockEpochNumber(min_block_number);

    if (min_epoch_number > epoch_number) {
      // This is after the target epoch.
      return true;
    }

    if (min_epoch_number == epoch_number &&
        parameters.chain_parameters.protocol_parameters.IsLastBlockInEpoch(min_block_number)) {
      // This is the last block in the target epoch, so it is finished.
      return true;
    }

    return false;
  }

  Optional<LedgerBlock> GetCommittedBlock(std::size_t node_index, LedgerBlockNumber block_number) {
    if (!peers[node_index].node) {
      // This node is not currently started.
      return {};
    }

    StorageDatabase& storage_database = peers[node_index].node->GetStorageDatabase();

    // Lookup the block hash.
    Optional<Hash> block_hash = storage_database.GetSmashData<Hash>(
        StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, block_number));
    if (!block_hash) {
      return std::nullopt;
    }

    // Lookup the block.
    return storage_database.GetSmashData<LedgerBlock>(
        StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, *block_hash));
  }

  Optional<LedgerBlock> GetLatestCommittedBlock(std::size_t node_index) {
    if (!peers[node_index].node) {
      // This node is not currently started.
      return {};
    }

    StorageDatabase& storage_database = peers[node_index].node->GetStorageDatabase();

    // Look up the latest block number.
    LedgerBlockNumber latest_block_number =
        storage_database
            .GetSmashData<LedgerBlockNumber>(
                StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER))
            .value_or(0);

    return GetCommittedBlock(node_index, latest_block_number);
  }

  std::vector<Optional<Hash>> GetAllCommittedBlocks(std::size_t node_index) {
    if (!peers[node_index].node) {
      // This node is not currently started.
      return {};
    }

    StorageDatabase& storage_database = peers[node_index].node->GetStorageDatabase();

    // Look up the latest block number.
    LedgerBlockNumber latest_block_number =
        storage_database
            .GetSmashData<LedgerBlockNumber>(
                StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER))
            .value_or(0);

    // Then collect the ledger blocks that this node has committed.
    std::vector<Optional<Hash>> ledger_blocks;
    ledger_blocks.resize(latest_block_number + 1);
    for (LedgerBlockNumber block_number = 0; block_number < latest_block_number; block_number++) {
      StorageKey storage_key =
          StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, block_number);
      if (!storage_database.HasData(storage_key)) {
        // This node has not executed this block.
        continue;
      }

      // Load the block hash.
      Hash block_hash = storage_database.GetSmashDataChecked<Hash>(storage_key);
      ledger_blocks[block_number] = block_hash;
    }
    return ledger_blocks;
  }
};