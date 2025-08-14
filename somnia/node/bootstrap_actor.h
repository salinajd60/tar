#pragma once

#include "somnia/lib/actor.h"
#include "somnia/parameters/parameters.h"
#include "somnia/protocol/protocol_outgoing_router.h"
#include "somnia/state/block.h"
#include "somnia/storage/storage_database.h"
#include "somnia/transport/http_client.h"

namespace somnia {

struct NodeActorManager;

struct BootstrapLedgerBlockLocallyFinished {
  LedgerBlockNumber ledger_block_number;
  Hash ledger_block_hash;
};

// All peers regularly broadcast this status message containing their latest block number. All nodes
// are guaranteed to send this message for the last block in an epoch (as this contains the block
// hash other nodes can start from).
struct BootstrapStatusMessage {
  // This is the last block that this node has locally executed.
  LedgerBlockNumber latest_executed_block_number;
  // This is the last block number that a node could start with.
  LedgerBlockNumber last_startable_block_number;
  // This is the final ledger block hash in `last_startable_block_number`.
  Hash last_startable_block;
  // If set, this is the genesis block hash according to this node.
  Optional<Hash> genesis_block_hash;
  // The message includes the sender along with the signature, so that the node can filter out
  // senders it doesn't want to even validate the signature for.
  Address sender;
  ecdsa::Signature signature;

  auto CollectProperties() const {
    return smash::Properties(latest_executed_block_number, last_startable_block_number,
                             last_startable_block, sender, signature, genesis_block_hash);
  }

  Hash CalculateMessageHash() const {
    return smash::HashMessage<"bootstrap_status">(latest_executed_block_number,
                                                  last_startable_block_number, last_startable_block,
                                                  genesis_block_hash);
  }

  bool Validate() const {
    return ecdsa::RecoverAddressFromSignature(CalculateMessageHash(), signature) ==
        Optional(sender);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "BootstrapStatusMessage(latest_executed_block_number: {}, "
        "last_startable_block_number: {}, last_startable_block: {}, genesis_block_hash: {})",
        latest_executed_block_number, last_startable_block_number, last_startable_block,
        genesis_block_hash);
  }
};

using BootstrapActorInput =
    std::variant<BootstrapLedgerBlockLocallyFinished, BootstrapStatusMessage>;

// The BootstrapActor is responsible for downloading the starting block from peers, and starting the
// node via `NodeActorManager::LoadStartingBlock`, as well as broadcasting the latest snapshot to
// other peers that are bootstrapping.
struct BootstrapActor : public Actor<BootstrapActorInput> {
  BootstrapActor(NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
                 StorageDatabase& storage_database, const crypto::PrivateKeys& our_private_keys,
                 const EpochManager& epoch_manager);

  bool NodeShouldContinueRunning() const;

private:
  struct LastLocallyFinishedBlock {
    LedgerBlockNumber block_number;
    Hash block_hash;
    RealClock::time_point time_finished;
  };

  struct EpochArchiveRequest {
    bool is_completed = false;
    RealClock::time_point starting_time;
    std::unique_ptr<http::Client> request_http_client;
  };

  enum class StartingBlockStrategy {
    // In this strategy, the node will wait for peers to send what block they are currently on, and
    // use this information to load from a recent block.
    WAITING_FOR_ANY_STARTING_BLOCK,

    // In this strategy, the node is wanting to start from genesis but it does not know the genesis
    // block hash, so it is waiting for this block hash from peers.
    WAITING_FOR_GENESIS_BLOCK,

    // In this strategy, the node is starting from a local block, so it does not need to wait for
    // anything.
    STARTING_FROM_LOCAL_BLOCK
  };

  NodeActorManager& node_actor_manager;
  const ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  crypto::PrivateKeys our_private_keys;
  const EpochManager& epoch_manager;
  ProtocolOutgoingRouter protocol_outgoing_router;
  // This is the strategy which the node has decided to bootstap with. This is only set between
  // OnStart and the starting block being set.
  Optional<StartingBlockStrategy> starting_block_strategy;
  // The bootstrapping process comes to a decision about which block to start with, at which point
  // this is set, and the snapshots start to get downloaded.
  Optional<Hash> ledger_block_to_start_with;
  // This is the genesis block hash which has either been filled
  // in locally, or received from a peer.
  Optional<Hash> genesis_block_hash;
  // This is the metric which is used to track the genesis block hash.
  Optional<GaugeMetric<std::uint64_t>> genesis_hash_metric;
  // This is set to the latest startable block hash which we have received from peers. This is used
  // when we are starting in the `WAITING_FOR_ANY_STARTING_BLOCK` mode.
  Optional<std::pair<Hash, LedgerBlockNumber>> latest_received_startable_block;
  Optional<LastLocallyFinishedBlock> latest_locally_finished_ledger_block;
  Optional<RealClock::time_point> time_received_first_ledger_block;
  // This can be set to false and the owner of the `Node` can destroy it.
  std::atomic_bool node_should_continue_running = true;
  UnorderedMap<Address, LedgerBlockNumber> latest_received_executed_blocks;
  bool previous_ready_state = false;

  virtual void OnStart() override;
  virtual void Tick() override;
  virtual void ProcessInput(BootstrapActorInput&& input) override;
  void StartLoadingBlock(Hash block_hash);
  void BroadcastStatusMessage();
  bool EnsureBlockAndSnapshotIsInStorageDatabase(Hash ledger_block_hash, bool is_genesis_block);
  void TryLoadStartingLedgerBlock();
  void GenesisHashLoaded();
  bool NodeUpToDate();
};

}  // namespace somnia