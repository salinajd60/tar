#include "bootstrap_actor.h"
#include "node_actor_manager.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/logging.h"
#include "somnia/lib/metrics.h"
namespace somnia {

BootstrapActor::BootstrapActor(NodeActorManager& node_actor_manager,
                               const ChainParameters& chain_parameters,
                               StorageDatabase& storage_database,
                               const crypto::PrivateKeys& our_private_keys,
                               const EpochManager& epoch_manager)
: Actor("bootstrap", 1024)
, node_actor_manager{node_actor_manager}
, chain_parameters{chain_parameters}
, storage_database{storage_database}
, our_private_keys{our_private_keys}
, epoch_manager{epoch_manager}
, protocol_outgoing_router{our_private_keys.GetAddress(),
                           node_actor_manager.protocol_network.GetAsyncProtocolNetwork()} {
  // Set a timer to repeatedly broadcast the current status to peers.
  event_loop.SetRepeatedTimer(
      chain_parameters.local_parameters.bootstrap_parameters.broadcast_interval,
      [this] { BroadcastStatusMessage(); });

  // Tick the bootstrapping logic periodically.
  SetTickInterval(chain_parameters.local_parameters.bootstrap_parameters.tick_interval);

  // Set a timer to log out the current block number.
  event_loop.SetRepeatedTimer(std::chrono::seconds(2), [this] {
    if (latest_locally_finished_ledger_block) {
      spdlog::info("BootstrapActor latest executed block {} hash {}",
                   latest_locally_finished_ledger_block->block_number,
                   latest_locally_finished_ledger_block->block_hash);
    }
  });

  if (chain_parameters.local_parameters.bootstrap_parameters.explicit_genesis_block_hash) {
    // Use the explicit genesis block hash in the bootstrap logic.
    genesis_block_hash =
        chain_parameters.local_parameters.bootstrap_parameters.explicit_genesis_block_hash;
    spdlog::info("BootstrapActor using explicitly passed genesis block hash {}",
                 *genesis_block_hash);
  } else {
    // See if we locally have the genesis block in our storage database, and load it if so.
    genesis_block_hash = storage_database.GetSmashData<Hash>(
        StorageKey::SingletonKey(StorageKeyType::GENESIS_BLOCK_HASH));
    if (genesis_block_hash) {
      spdlog::info("BootstrapActor using locally loaded genesis block hash {}",
                   *genesis_block_hash);
    }
  }

  if (genesis_block_hash) {
    GenesisHashLoaded();
  }
}

bool BootstrapActor::NodeShouldContinueRunning() const {
  return node_should_continue_running;
}

void BootstrapActor::OnStart() {
  REACHABLE("BootstrapActor::OnStart");

  if (chain_parameters.local_parameters.bootstrap_parameters.explicit_starting_block_hash) {
    // Load the starting block via the explicit flag.
    Hash starting_block_hash =
        *chain_parameters.local_parameters.bootstrap_parameters.explicit_starting_block_hash;
    spdlog::info("BootstrapActor starting from explicit block hash {}", starting_block_hash);
    StartLoadingBlock(starting_block_hash);
    return;
  }

  if (chain_parameters.local_parameters.bootstrap_parameters.no_history_gaps) {
    // We have been instructed to not leave any gaps in the history, so we should start from the
    // first missing epoch.
    EpochNumber first_unfinished_epoch_number = 0;
    while (storage_database.GetFinalLedgerBlockHashInFinishedEpoch(first_unfinished_epoch_number)) {
      first_unfinished_epoch_number++;
    }
    spdlog::info("BootstrapActor found the first unfinished epoch number to be {}",
                 first_unfinished_epoch_number);

    // Then find the last block in the previous epoch, which is the last block we can start from.
    EpochNumber last_finished_epoch = 0;
    if (first_unfinished_epoch_number > 0) {
      last_finished_epoch = first_unfinished_epoch_number - 1;
    }
    LedgerBlockNumber start_ledger_block_number =
        chain_parameters.protocol_parameters.GetLastBlockInEpoch(last_finished_epoch);

    // Then bound this block number by the latest startable ledger block number that we have
    // locally.
    auto maximum_ledger_block = storage_database.GetSmashData<std::pair<LedgerBlockNumber, Hash>>(
        StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK));
    if (maximum_ledger_block && start_ledger_block_number > maximum_ledger_block->first) {
      start_ledger_block_number = maximum_ledger_block->first;
    }

    // And find the epoch that this starting block is a part of.
    EpochNumber starting_epoch_number =
        chain_parameters.protocol_parameters.GetBlockEpochNumber(start_ledger_block_number);

    // If this is a non-genesis epoch, we must have locally finished it, as we are guaranteed to be
    // <= first_unfinished_epoch_number.
    RELEASE_ASSERT(starting_epoch_number <= first_unfinished_epoch_number);
    Optional<Hash> starting_ledger_block_hash =
        storage_database.GetFinalLedgerBlockHashInFinishedEpoch(starting_epoch_number);
    if (!starting_ledger_block_hash) {
      RELEASE_ASSERT(starting_epoch_number == 0);
      spdlog::info("BootstrapActor missing genesis block hash, waiting for it from peers.");
      starting_block_strategy = StartingBlockStrategy::WAITING_FOR_GENESIS_BLOCK;
      return;
    } else {
      // Start from this block.
      StartLoadingBlock(*starting_ledger_block_hash);
      return;
    }
  }

  // Otherwise start from the latest locally startable block.
  auto start_ledger_block = storage_database.GetSmashData<std::pair<LedgerBlockNumber, Hash>>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK));
  if (!start_ledger_block) {
    spdlog::info(
        "BootstrapActor has no latest startable block to start from. It will wait for a startable "
        "block from peers.");
    starting_block_strategy = StartingBlockStrategy::WAITING_FOR_ANY_STARTING_BLOCK;
  } else {
    // Start from this block.
    StartLoadingBlock(start_ledger_block->second);
  }
}

void BootstrapActor::Tick() {
  if (starting_block_strategy &&
      *starting_block_strategy == StartingBlockStrategy::WAITING_FOR_ANY_STARTING_BLOCK &&
      latest_received_startable_block) {
    if (RealClock::now() - *time_received_first_ledger_block >=
        chain_parameters.local_parameters.bootstrap_parameters.time_to_wait_for_bootstrap) {
      // We have received a startable block from a peer, and enough time has elapsed to get the best
      // answer. Use this.
      spdlog::info("BootstrapActor using received starting block {} at number {}",
                   latest_received_startable_block->first, latest_received_startable_block->second);
      starting_block_strategy.reset();
      StartLoadingBlock(latest_received_startable_block->first);
    }
  }

  if (starting_block_strategy &&
      *starting_block_strategy == StartingBlockStrategy::WAITING_FOR_GENESIS_BLOCK &&
      genesis_block_hash) {
    // We have a genesis block. Use this.
    spdlog::info("BootstrapActor using received genesis block {}", *genesis_block_hash);
    starting_block_strategy.reset();
    StartLoadingBlock(*genesis_block_hash);
  }

  if (ledger_block_to_start_with && genesis_block_hash) {
    TryLoadStartingLedgerBlock();
  }

  bool node_up_to_date = NodeUpToDate();
  if (node_up_to_date && !previous_ready_state) {
    spdlog::info("Setting node {} API server ready", our_private_keys.GetAddress());
    node_actor_manager.api_server_actor.BlockingSend(SetNodeIsReadyMessage{true});
    previous_ready_state = true;
  } else if (!node_up_to_date && previous_ready_state) {
    spdlog::info("Setting node {} API server not ready", our_private_keys.GetAddress());
    node_actor_manager.api_server_actor.BlockingSend(SetNodeIsReadyMessage{false});
    previous_ready_state = false;
  }
}

bool BootstrapActor::NodeUpToDate() {
  if (!latest_locally_finished_ledger_block) {
    // We have not finished any ledger block so the node is not ready.
    return false;
  }

  // Load the latest finished epoch number.
  EpochNumber current_epoch_number = chain_parameters.protocol_parameters.GetBlockEpochNumber(
      latest_locally_finished_ledger_block->block_number);

  // See if we have locally loaded this epoch.
  if (!epoch_manager.HasEpoch(current_epoch_number)) {
    return false;
  }

  // Load the current epoch data.
  const EpochData& current_epoch = epoch_manager.GetEpoch(current_epoch_number);

  // Load the latest received block number from each peer in the committee. If we have received no
  // block number, default to zero, making the local node not ready if it is not connected to at
  // least 50% of validators.
  std::vector<LedgerBlockNumber> peer_block_numbers;
  for (const Address& peer : current_epoch.committee_node_addresses) {
    if (latest_received_executed_blocks.contains(peer)) {
      peer_block_numbers.emplace_back(latest_received_executed_blocks.at(peer));
    } else {
      peer_block_numbers.emplace_back(0);
    }
  }

  // Then find the median block number.
  std::sort(peer_block_numbers.begin(), peer_block_numbers.end());
  const LedgerBlockNumber median_block_number = peer_block_numbers[peer_block_numbers.size() / 2];

  // And compare this to our local block number.
  return latest_locally_finished_ledger_block->block_number <= median_block_number +
          chain_parameters.local_parameters.bootstrap_parameters.latest_block_threshold &&
      latest_locally_finished_ledger_block->block_number +
          chain_parameters.local_parameters.bootstrap_parameters.latest_block_threshold >=
      median_block_number;
}

void BootstrapActor::ProcessInput(BootstrapActorInput&& input) {
  Match(
      std::move(input),
      [&](BootstrapLedgerBlockLocallyFinished&& message) {
        // Update the latest block.
        latest_locally_finished_ledger_block.emplace(LastLocallyFinishedBlock{
            message.ledger_block_number, message.ledger_block_hash, RealClock::now()});
        latest_received_executed_blocks.insert_or_assign(our_private_keys.GetAddress(),
                                                         message.ledger_block_number);

        if (chain_parameters.protocol_parameters.IsLastBlockInEpoch(message.ledger_block_number)) {
          // We have finished an epoch. Try and request the replay data for the next epoch.
          storage_database.RequestStorageArchive("replay", message.ledger_block_hash);
        }

        if (chain_parameters.local_parameters.stop_at_block_number > 0 &&
            chain_parameters.local_parameters.stop_at_block_number == message.ledger_block_number) {
          spdlog::info(
              "The node has been instructed to stop at block number {}, and this has been reached. "
              "Exiting.",
              message.ledger_block_number);

          // Flush the storage database.
          storage_database.FlushAllInMemoryData();

          // Then notify the owner of the `Node` that we want to stop.
          node_should_continue_running = false;
        }
      },
      [&](BootstrapStatusMessage&& message) {
        latest_received_executed_blocks.insert_or_assign(message.sender,
                                                         message.latest_executed_block_number);

        if (latest_locally_finished_ledger_block) {
          // We have already started the chain.
          return;
        }

        if (!chain_parameters.local_parameters.bootstrap_parameters.known_validators.empty()) {
          if (!chain_parameters.local_parameters.bootstrap_parameters.known_validators.count(
                  message.sender)) {
            // This is not from one of our known validators.
            return;
          }

          if (!message.Validate()) {
            // This message said it was from a known validator, but the signature is not valid.
            return;
          }
        }

        if (!chain_parameters.protocol_parameters.CanStartFromBlock(
                message.last_startable_block_number) ||
            message.last_startable_block_number > message.latest_executed_block_number) {
          // This is an invalid message.
          return;
        }

        // See if this is our first received ledger block.
        if (!time_received_first_ledger_block) {
          time_received_first_ledger_block = RealClock::now();
        }

        // Update the received genesis block.
        if (!genesis_block_hash) {
          genesis_block_hash = message.genesis_block_hash;
          if (genesis_block_hash) {
            GenesisHashLoaded();
          }
        }

        // Update the highest received startable ledger block.
        if (!latest_received_startable_block ||
            message.last_startable_block_number > latest_received_startable_block->second) {
          EpochNumber start_epoch_number = chain_parameters.protocol_parameters.GetBlockEpochNumber(
              message.last_startable_block_number);
          if (start_epoch_number % chain_parameters.local_parameters.fresh_startup_epoch_interval !=
              0) {
            spdlog::warn(
                "Received startup epoch {} which does not match configured interval {}. Ignoring.",
                start_epoch_number, chain_parameters.local_parameters.fresh_startup_epoch_interval);
          } else {
            latest_received_startable_block.emplace(message.last_startable_block,
                                                    message.last_startable_block_number);
          }
        }
      });
}

void BootstrapActor::StartLoadingBlock(Hash block_hash) {
  RELEASE_ASSERT(!ledger_block_to_start_with);
  RELEASE_ASSERT(!starting_block_strategy);

  spdlog::info("BootstrapActor starting to load from block {}", block_hash);
  ledger_block_to_start_with = block_hash;
}

void BootstrapActor::BroadcastStatusMessage() {
  if (!latest_locally_finished_ledger_block) {
    // We have not finished any ledger block. Nothing to broadcast.
    return;
  }

  // Broadcast the status to all peers.
  BootstrapStatusMessage status_message;

  // Add the most recently executed block.
  status_message.latest_executed_block_number = latest_locally_finished_ledger_block->block_number;

  // Add the latest startable block, whose epoch interval matches our configured startup interval.
  auto latest_startable_block = storage_database.GetSmashData<std::pair<LedgerBlockNumber, Hash>>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK));
  if (!latest_startable_block) {
    // We do not have any block other peers can start from. Don't broadcast yet.
    return;
  }

  // Move this down to the last epoch at the startup interval, if this is not the genesis block.
  if (latest_startable_block->first > 0) {
    EpochNumber latest_startable_epoch =
        chain_parameters.protocol_parameters.GetBlockEpochNumber(latest_startable_block->first);
    latest_startable_epoch = chain_parameters.local_parameters.fresh_startup_epoch_interval *
        (latest_startable_epoch / chain_parameters.local_parameters.fresh_startup_epoch_interval);
    // Then lookup the final block in this epoch.
    LedgerBlockNumber final_block_number =
        chain_parameters.protocol_parameters.GetLastBlockInEpoch(latest_startable_epoch);
    Optional<Hash> block_hash = storage_database.GetSmashData<Hash>(
        StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, final_block_number));
    if (!block_hash) {
      // We do not have any broadcastable startup block. Don't broadcast yet.
      return;
    }
    latest_startable_block->first = final_block_number;
    latest_startable_block->second = *block_hash;
  }

  // Then add this startable block onto the broadcast message.
  status_message.last_startable_block_number = latest_startable_block->first;
  status_message.last_startable_block = latest_startable_block->second;

  // Add the genesis block hash, if we have it.
  status_message.genesis_block_hash = storage_database.GetSmashData<Hash>(
      StorageKey::SingletonKey(StorageKeyType::GENESIS_BLOCK_HASH));

  // And sign the status message.
  status_message.sender = our_private_keys.GetAddress();
  status_message.signature = ecdsa::CreateSignature(status_message.CalculateMessageHash(),
                                                    our_private_keys.GetECDSAPrivateKey());

  spdlog::debug("Node {} broadcasting {} to all peers.", our_private_keys.GetAddress(),
                status_message);
  protocol_outgoing_router.BroadcastMessageToAllPeers(status_message);
  protocol_outgoing_router.FlushMessages();
}

bool BootstrapActor::EnsureBlockAndSnapshotIsInStorageDatabase(Hash ledger_block_hash,
                                                               bool is_genesis_block) {
  // We first optimistically assume the block and snapshot is locally present, and check to see if
  // that is the case. If these are not present, we attempt to download the storage archive that
  // should contain the required data, and if that fails, we request the data from peers.
  LedgerBlock ledger_block;
  if (storage_database.GetSmashData(
          StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, ledger_block_hash),
          ledger_block)) {
    // We have the ledger block in our local database, make sure we can actually start from this
    // block.
    if (!chain_parameters.protocol_parameters.CanStartFromBlock(
            ledger_block.consensus_block.block_number)) {
      spdlog::fatal(
          "Attempt to start from block {} at number {} which is not at the end of an epoch or the "
          "genesis block, so it cannot be started from.",
          ledger_block.ledger_block_hash, ledger_block.consensus_block.block_number);
    }

    // Then see if we have the snapshot, without yet requesting it from peers.
    if (WorldState::HasDataForSnapshot(storage_database,
                                       ledger_block.execution_block.execution_state_snapshot,
                                       StorageKeyType::SNAPSHOT_BLOB)) {
      // We also have the snapshot, so we locally have all required data for this block. This is the
      // happy path if the node is restarting from a locally executed epoch.
      return true;
    }
  }

  // We do not have the block or snapshot. Try and download the storage archive that will contain
  // all required data.
  storage_database.RequestStorageArchive("snapshot", ledger_block_hash);

  if (storage_database.IsStorageArchiveRequestInFlight("snapshot", ledger_block_hash)) {
    // We are currently trying to download the storage archive containing the block and snapshots,
    // so wait until that request finishes or times out before we request the data from peers.
    return false;
  }

  if (chain_parameters.local_parameters.bootstrap_parameters.never_request_snapshot_from_peers) {
    spdlog::fatal(
        "Storage archive request for snapshot {} timed out or failed. Quitting as "
        "never_request_snapshot_from_peers is set.",
        ledger_block_hash);
    return false;
  }

  // We have finished attempting to download from the storage archive, so get or request the block
  // data from peers.
  if (!storage_database.GetOrRequestSmashProtocolData(
          StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, ledger_block_hash),
          ledger_block)) {
    // We need to wait for this block.
    return false;
  }

  // We now have the block, get or request the snapshot. If this is the genesis block, we load the
  // snapshot blobs using a special key type `GENESIS_SNAPSHOT_BLOB`, as every non-Byzantine node
  // downloads and stores that data forever (as it is not recoverable via a replay).
  if (!WorldState::EnsureDataForSnapshot(storage_database,
                                         ledger_block.execution_block.execution_state_snapshot,
                                         is_genesis_block ? StorageKeyType::GENESIS_SNAPSHOT_BLOB
                                                          : StorageKeyType::SNAPSHOT_BLOB)) {
    // We need to wait for the snapshot data to be downloaded.
    return false;
  }

  if (is_genesis_block) {
    // We have downloaded the snapshot blobs into the `GENESIS_SNAPSHOT_BLOB` key type, but if we
    // are starting from the genesis block, we need the data to be in the `SNAPSHOT_BLOB` key type.
    // Simply copy them across.
    std::vector<Hash> genesis_snapshot_blobs;
    RELEASE_ASSERT(WorldState::EnsureDataForSnapshot(
        storage_database, ledger_block.execution_block.execution_state_snapshot,
        genesis_snapshot_blobs, StorageKeyType::GENESIS_SNAPSHOT_BLOB));
    for (const Hash& genesis_blob_hash : genesis_snapshot_blobs) {
      if (storage_database.HasData(
              StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, genesis_blob_hash))) {
        // We already have this blob in `SNAPSHOT_BLOB`.
        continue;
      }

      storage_database.SetData(
          StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, genesis_blob_hash),
          storage_database.GetDataChecked(
              StorageKey::KeyFromHash(StorageKeyType::GENESIS_SNAPSHOT_BLOB, genesis_blob_hash)));
    }
  }

  return true;
}

void BootstrapActor::TryLoadStartingLedgerBlock() {
  RELEASE_ASSERT(ledger_block_to_start_with);
  RELEASE_ASSERT(genesis_block_hash);

  // Make sure we have the blocks and snapshots locally available for the starting block, as well as
  // the genesis block. This will download this data if it is not locally present.
  bool has_starting_snapshot =
      EnsureBlockAndSnapshotIsInStorageDatabase(*ledger_block_to_start_with, false);
  bool has_genesis_snapshot = EnsureBlockAndSnapshotIsInStorageDatabase(*genesis_block_hash, true);
  if (!has_starting_snapshot || !has_genesis_snapshot) {
    return;
  }

  // Load the starting block from the storage database, which must now be present.
  LedgerBlock starting_ledger_block =
      storage_database.GetSmashDataChecked<LedgerBlock>(StorageKey::KeyFromHash(
          StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, *ledger_block_to_start_with));

  // Save the genesis block hash into the storage database so that we can share it with future
  // peers.
  storage_database.SetSmashData(StorageKey::SingletonKey(StorageKeyType::GENESIS_BLOCK_HASH),
                                *genesis_block_hash);

  // We must start with a ledger block that included a fresh snapshot.
  RELEASE_ASSERT(starting_ledger_block.execution_block.state_snapshot_block_number ==
                 starting_ledger_block.consensus_block.block_number);

  // Then try and load the data needed for consensus.
  if (!ConsensusManager::EnsureDataIsLoadedToStartConsensus(chain_parameters, storage_database,
                                                            starting_ledger_block)) {
    return;
  }

  // Try and request the replay epoch for the epoch for the epoch we are about to start with. This
  // loads the PBFT and data chain data required for this starting epoch. Future epoch replay
  // archives get downloaded when each epoch finishes.
  storage_database.RequestStorageArchive("replay", starting_ledger_block.ledger_block_hash);

  // Update the latest ledger block, as we are now loading from this block.
  storage_database.SetSmashData(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER),
      starting_ledger_block.consensus_block.block_number);

  // Update the latest startable ledger block, as we are already starting from this block.
  storage_database.SetSmashData<std::pair<LedgerBlockNumber, Hash>>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK),
      {starting_ledger_block.consensus_block.block_number,
       starting_ledger_block.ledger_block_hash});

  // We have all of the data required to start. Ask the consensus actor to start from this block.
  spdlog::info("BootstrapActor successfully loaded starting block number {} hash {}",
               starting_ledger_block.consensus_block.block_number,
               starting_ledger_block.ledger_block_hash);
  node_actor_manager.consensus_actor.BlockingSend(ConsensusStartFromBlock{starting_ledger_block});
  ledger_block_to_start_with.reset();

  // And mark that we have now started execution from a block.
  latest_locally_finished_ledger_block =
      LastLocallyFinishedBlock{starting_ledger_block.consensus_block.block_number,
                               starting_ledger_block.ledger_block_hash, RealClock::now()};
}

void BootstrapActor::GenesisHashLoaded() {
  RELEASE_ASSERT(genesis_block_hash);

  if (genesis_hash_metric) {
    // We have already set the metric.
    return;
  }
  spdlog::info("BootstrapActor is using genesis block {}", *genesis_block_hash);
  genesis_hash_metric.emplace("genesis_block",
                              MetricLabels{
                                  {"hash", HashToHexString(*genesis_block_hash)},
                              });
  genesis_hash_metric->Set(1);
}

}  // namespace somnia