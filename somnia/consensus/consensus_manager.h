#pragma once

#include "consensus_transaction.h"
#include "somnia/consensus/consensus_peer_liveness_manager.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/block.h"

namespace somnia {

namespace pbft {
struct PbftNode;
}

// The consensus manager periodically sends out a heartbeat message containing which epoch they are
// on, so that other nodes can respond with a `ConsensusFinishedNetworkMessage` message if they have
// locally finished that epoch.
struct ConsensusManagerHeartbeatMessage {
  Address sender;
  EpochNumber epoch_number;

  auto CollectProperties() const {
    return smash::Properties(sender, epoch_number);
  }
};

// When a node receives a `ConsensusManagerHeartbeatMessage` for an old epoch, it responds to the
// sender with a `ConsensusFinishedNetworkMessage`, which allows the sender to request the
// pbft::FinalisedNetworkReceipt from the storage database, and finish the old network.
struct ConsensusFinishedNetworkMessage {
  EpochNumber epoch_number;
  Hash finalised_network_receipt_hash;

  auto CollectProperties() const {
    return smash::Properties(epoch_number, finalised_network_receipt_hash);
  }
};

struct ConsensusPbftMessage {
  std::vector<std::uint8_t> serialised_pbft_message;

  auto CollectProperties() const {
    return smash::Properties(serialised_pbft_message);
  }
};

using ConsensusManagerMessage = TaggedVariant<TaggedElement<ConsensusFinishedNetworkMessage, 1>,
                                              TaggedElement<ConsensusPbftMessage, 2>,
                                              TaggedElement<ConsensusManagerHeartbeatMessage, 3>>;

struct ConsensusManager {
public:
  struct Interface {
    virtual ~Interface() = default;
    virtual void EpochStarted(EpochNumber epoch_number) = 0;
    virtual void ConsensusBlockCommitted(const ConsensusBlock& consensus_block) = 0;
    virtual void EpochFinished(EpochNumber epoch_number) = 0;
    virtual void VotePeersAsInactive(const std::vector<Address>& peers) = 0;
  };

  ConsensusManager(ChainParameters chain_parameters, StorageDatabase& storage_database,
                   ProtocolOutgoingRouter& protocol_outgoing_router,
                   const crypto::PrivateKeys& our_private_keys, Interface& interface,
                   const EpochManager& epoch_manager, const LedgerBlock& starting_ledger_block);
  ~ConsensusManager();

  NON_COPYABLE_OR_MOVABLE(ConsensusManager);

  // This will download the required LedgerBlocks needed to start consensus. Consensus can only
  // start when this returns true.
  static bool EnsureDataIsLoadedToStartConsensus(const ChainParameters& chain_parameters,
                                                 StorageDatabase& storage_database,
                                                 const LedgerBlock& starting_ledger_block);
  void Tick();
  void ReceivedMessage(const ConsensusManagerHeartbeatMessage& message);
  void ReceivedMessage(const ConsensusFinishedNetworkMessage& message);
  void ReceivedMessage(const ConsensusPbftMessage& message);
  void SubmitTransaction(const AdvanceDataChainTransaction& transaction);

private:
  friend struct ConsensusManagerPbftInterface;

  struct Epoch {
    EpochNumber epoch_number;
    std::unique_ptr<pbft::PbftNode> pbft_node;
    std::vector<std::uint8_t> pending_pbft_messages;
    std::vector<AdvanceDataChainTransaction> pending_submitted_transactions;
    std::vector<std::pair<SequenceNumber, Hash>> pending_sequence_commitments;
  };

  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  ProtocolOutgoingRouter& protocol_outgoing_router;
  crypto::PrivateKeys our_private_keys;
  Interface& interface;
  EpochNumber current_epoch_number;
  LedgerBlock starting_ledger_block;
  ConsensusBlock last_committed_block;
  const EpochManager& epoch_manager;
  std::unique_ptr<struct ConsensusManagerPbftInterface> pbft_interface;
  std::unique_ptr<struct ConsensusDataChainManager> consensus_data_chain_manager;
  ConsensusPeerLivenessManager peer_liveness_manager{chain_parameters,
                                                     our_private_keys.GetAddress()};
  OrderedMap<EpochNumber, std::unique_ptr<Epoch>> epochs;
  BackgroundShardedExecutor request_validator_executor;
  RealClock::time_point next_heartbeat_time = RealClock::now();

  void TryStartEpoch();
  Epoch& GetOrCreateEpoch(EpochNumber epoch_number);
  std::unique_ptr<pbft::PbftNode> CreatePBFTNode(EpochNumber epoch_number,
                                                 UnixTimestampMillis epoch_start_time);
};

}  // namespace somnia