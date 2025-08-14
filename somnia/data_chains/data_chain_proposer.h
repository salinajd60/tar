#pragma once

#include "somnia/consensus/consensus_transaction.h"
#include "somnia/data_chains/data_chain.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/address.h"
#include "somnia/mempool/mempool.h"
#include "somnia/parameters/parameters.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/state/block.h"

namespace somnia {

// This class is responsible for creating new data chains, and proposing new blocks to go onto those
// data chains. There is currently one of these ran on each validator node.
struct DataChainProposer {
  DataChainProposer(ChainParameters chain_parameters, StorageDatabase& storage_database,
                    ProtocolOutgoingRouter& protocol_outgoing_router,
                    PeerNetworkTransport& data_network,
                    std::function<void(AdvanceDataChainTransaction)> emit_consensus_transaction,
                    crypto::PrivateKeys our_private_keys, crypto::PublicKeys our_public_keys,
                    const EpochManager& epoch_manager, EpochNumber data_chain_epoch_number,
                    mempool::Mempool& mempool, mempool::ProposerThread& mempool_proposer_thread,
                    DataChainCompressor& data_chain_compressor);

  const DataChainId& GetDataChainId() const;
  void ConsensusBlockReachedConsensus(const ConsensusBlock& consensus_block);
  void LedgerBlockExecuted(const LedgerBlock& ledger_block);
  void Tick();
  void
  ReceivedProofOfHeadCommitment(const DataChain::ProofOfHeadCommitment& proof_of_head_commitment);

private:
  enum class ProposedBlockStatus {
    WAITING_FOR_AVAILABILITY_QUORUM,
    WAITING_FOR_CONSENSUS,
    WAITING_FOR_EXECUTE
  };

  // This represents each published data chain block, until it is committed.
  struct PendingDataChainBlock {
    ProposedBlockStatus status;
    DataChain::HeadCommitment head_commitment;
    RealClock::time_point publish_time;
    Optional<RealClock::time_point> quorum_time;
    Optional<RealClock::time_point> consensus_time;
    UnorderedMap<HashableAddress, PartialSignature> received_proofs;
  };

  struct PublishedBlock {
    Hash block_hash;
    FrontendResources data_chain_block_resources;
    FrontendResources total_resources_committed;
  };

  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  ProtocolOutgoingRouter& protocol_outgoing_router;
  PeerNetworkTransport& data_network;
  DataChainCompressor& data_chain_compressor;
  std::function<void(AdvanceDataChainTransaction)> emit_consensus_transaction;
  crypto::PrivateKeys our_private_keys;
  crypto::PublicKeys our_public_keys;
  DataChainId data_chain_id;
  EpochNumber data_chain_epoch_number;
  mempool::Mempool& mempool;
  mempool::ProposerThread& mempool_proposer_thread;
  EpochData epoch_data;
  std::vector<PublishedBlock> published_block_chain;
  UnorderedMap<HashableHash, DataChainBlockNumber> published_block_hashes;
  DataChainBlockNumber next_block_number_to_create = 0;
  FrontendResources total_resources_published = {};
  Optional<std::uint64_t> last_executed_data_chain_block_number;
  DataChainBlockNumber next_data_chain_block_number_to_reach_consensus = 0;
  UnorderedMap<DataChainBlockNumber, PendingDataChainBlock> pending_blocks;
  RealClock::time_point last_heartbeat_time = RealClock::now();
  bool is_ready_to_start = false;

  void PublishNewBlock(DataChainCompressor::CompressedBlock compressed_block);
};

}  // namespace somnia