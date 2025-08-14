#include "somnia/data_chains/data_chain_proposer.h"
#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/common_basic.h"

namespace somnia {

inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainBlocksPublished{
    "data_chain_blocks_published"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainBlocksPublishedReachedQuorum{
    "data_chain_blocks_published_reached_quorum"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainBlocksPublishedCommitted{
    "data_chain_blocks_published_commited"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainBlocksPublishedExecuted{
    "data_chain_blocks_published_executed"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainBytesPublished{
    "data_chain_bytes_published"};
inline GaugeMetric<std::int64_t> kDataChainPublishDistanceFromCommitted{
    "data_chain_publish_distance_from_committed"};
inline GaugeMetric<std::uint64_t> kDataChainPublishAtBlockLimit{"publish_at_block_limit"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainLatencyCountExecution{
    "data_chain_latency_counts", {{"stage", "execution"}}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainLatencyCountConsensus{
    "data_chain_latency_counts", {{"stage", "consensus"}}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainLatencyCountsNumSamples{
    "data_chain_latency_counts_num_samples"};

DataChainProposer::DataChainProposer(
    ChainParameters chain_parameters, StorageDatabase& storage_database,
    ProtocolOutgoingRouter& protocol_outgoing_router, PeerNetworkTransport& data_network,
    std::function<void(AdvanceDataChainTransaction)> emit_consensus_transaction,
    crypto::PrivateKeys our_private_keys, crypto::PublicKeys our_public_keys,
    const EpochManager& epoch_manager, EpochNumber data_chain_epoch_number,
    mempool::Mempool& mempool, mempool::ProposerThread& mempool_proposer_thread,
    DataChainCompressor& data_chain_compressor)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, protocol_outgoing_router{protocol_outgoing_router}
, data_network{data_network}
, data_chain_compressor{data_chain_compressor}
, emit_consensus_transaction{emit_consensus_transaction}
, our_private_keys{our_private_keys}
, our_public_keys{our_public_keys}
, data_chain_epoch_number{data_chain_epoch_number}
, mempool{mempool}
, mempool_proposer_thread{mempool_proposer_thread}
, epoch_data{epoch_manager.GetEpoch(data_chain_epoch_number)} {
  // Create our data chain ID.
  data_chain_id.data_chain_owner = our_private_keys.GetAddress();
  data_chain_id.data_chain_epoch_number = data_chain_epoch_number;

  // We should not propose more in flight data chain blocks than we can advance.
  RELEASE_ASSERT(
      chain_parameters.local_parameters.max_publishable_data_chain_blocks_past_executed <=
      chain_parameters.protocol_parameters.maximum_advanceable_data_chain_blocks);

  // Start a new epoch on the compressor, which resets the streaming compressor.
  data_chain_compressor.StartEpoch(data_chain_epoch_number);
}

const DataChainId& DataChainProposer::GetDataChainId() const {
  return data_chain_id;
}

void DataChainProposer::ConsensusBlockReachedConsensus(const ConsensusBlock& consensus_block) {
  // See if any of our data chain blocks were committed.
  auto now = RealClock::now();
  for (const Hash& data_chain_block_hash : consensus_block.data_chain_blocks) {
    if (!published_block_hashes.count(data_chain_block_hash)) {
      // This block is not from our data chain.
      continue;
    }

    DataChainBlockNumber data_chain_block_number = published_block_hashes.at(data_chain_block_hash);
    if (data_chain_block_number < next_data_chain_block_number_to_reach_consensus) {
      // We have already been notified that this block has reached consensus (this can get double
      // called by `LedgerBlockExecuted`).
      continue;
    }
    RELEASE_ASSERT(data_chain_block_number == next_data_chain_block_number_to_reach_consensus);
    next_data_chain_block_number_to_reach_consensus++;

    spdlog::debug("Our data chain reached consensus at block number {} in consensus block {}",
                  data_chain_block_number, consensus_block.block_number);

    // Look up this block.
    RELEASE_ASSERT(pending_blocks.contains(data_chain_block_number));
    PendingDataChainBlock& pending_block = pending_blocks.at(data_chain_block_number);

    // Record the time this block reached consensus.
    pending_block.consensus_time = now;
    pending_block.status = ProposedBlockStatus::WAITING_FOR_EXECUTE;

    // And inform the mempool that this block has been committed.
    mempool.OnDataChainBlockCommitted(mempool_proposer_thread, data_chain_block_number);

    kDataChainBlocksPublishedCommitted.Increment();
  }
}

void DataChainProposer::LedgerBlockExecuted(const LedgerBlock& ledger_block) {
  // For this LedgerBlock to have been executed, it must also have been committed, but these
  // notifications can happen out of order.
  ConsensusBlockReachedConsensus(ledger_block.consensus_block);

  // Look to see if any of our published data chain blocks were executed in this ledger block.
  auto now = RealClock::now();
  for (const Hash& data_chain_block_hash : ledger_block.consensus_block.data_chain_blocks) {
    if (!published_block_hashes.count(data_chain_block_hash)) {
      // We did not publish this block.
      continue;
    }

    // We did publish this block. Look up the block number.
    DataChainBlockNumber data_chain_block_number = published_block_hashes.at(data_chain_block_hash);

    // Look up this block. It must exist.
    RELEASE_ASSERT(pending_blocks.count(data_chain_block_number));
    PendingDataChainBlock& pending_block = pending_blocks.at(data_chain_block_number);

    // We must have already reached consensus for this height to be executed.
    RELEASE_ASSERT(pending_block.status == ProposedBlockStatus::WAITING_FOR_EXECUTE);

    RELEASE_ASSERT(pending_block.consensus_time);
    UnixTimestampMillis consensus_time = 0;
    if (pending_block.quorum_time && *pending_block.consensus_time >= *pending_block.quorum_time) {
      consensus_time =
          DurationToUnixMillis(*pending_block.consensus_time - *pending_block.quorum_time);
    }
    auto execution_time = DurationToUnixMillis(now - *pending_block.consensus_time);
    spdlog::debug(
        "Our data chain {} has been executed at block number {}. It took {} ms for execution, {} "
        "ms for consensus, and {} ms since publishing.",
        data_chain_id, data_chain_block_number, execution_time, consensus_time,
        DurationToUnixMillis(now - pending_block.publish_time));
    kDataChainBlocksPublishedExecuted.Increment();
    kDataChainLatencyCountConsensus.Increment(consensus_time);
    kDataChainLatencyCountExecution.Increment(execution_time);
    kDataChainLatencyCountsNumSamples.Increment();

    // Then remove the pending block.
    pending_blocks.erase(data_chain_block_number);

    // And update the last executed block number.
    RELEASE_ASSERT(!last_executed_data_chain_block_number ||
                   data_chain_block_number == *last_executed_data_chain_block_number + 1);
    last_executed_data_chain_block_number = data_chain_block_number;
  }
}

void DataChainProposer::Tick() {
  if (!is_ready_to_start) {
    // We should only start proposing when we are connected to 2f + 1 of the votes in this data
    // chain's epoch.
    std::uint64_t sum_of_peer_votes = 0;
    for (const auto& peer : data_network.GetConnectedPeers()) {
      if (epoch_data.IsInCommittee(peer.address)) {
        sum_of_peer_votes += epoch_data.GetNumVotes(peer.address);
      }
    }

    if (sum_of_peer_votes >= kTwoFPlusOneVotes) {
      spdlog::info("Data chain proposer for {} is now ready to start.", data_chain_id);
      is_ready_to_start = true;
    } else {
      // Wait for more connected peers.
      return;
    }
  }

  // We shouldn't publish more than max_publishable_data_chain_blocks_past_executed more
  // data chain blocks than we have executed.
  std::size_t max_possible_publishable_data_chain_blocks =
      last_executed_data_chain_block_number.value_or(0) + 1 +
      chain_parameters.local_parameters.max_publishable_data_chain_blocks_past_executed;
  kDataChainPublishDistanceFromCommitted.Set(
      static_cast<std::int64_t>(next_block_number_to_create) -
      static_cast<std::int64_t>(last_executed_data_chain_block_number.value_or(0) + 1));

  // Flush the pending data chain blocks, up to the limit we are allowed to publish.
  std::size_t num_blocks_we_have_already_requested = next_block_number_to_create;
  std::size_t max_num_blocks_we_can_request = 0;
  if (max_possible_publishable_data_chain_blocks > num_blocks_we_have_already_requested) {
    max_num_blocks_we_can_request =
        max_possible_publishable_data_chain_blocks - num_blocks_we_have_already_requested;
    kDataChainPublishAtBlockLimit.Set(0);
  } else {
    kDataChainPublishAtBlockLimit.Set(1);
  }

  // Then send up to this limit of blocks out of the mempool and into the compressor.
  for (std::size_t i = 0; i < max_num_blocks_we_can_request; i++) {
    if (!data_chain_compressor.CanAddAnotherDataChainBlock()) {
      // There is not enough space in the compressor to process another block.
      break;
    }

    auto created_block = mempool.TryPopCreatedDataChainBlock(mempool_proposer_thread);
    if (!created_block) {
      // There are no more blocks from the mempool.
      break;
    }

    // There is a new block created from the mempool. Send the block data to our streaming
    // compressor.
    DataChainBlockNumber block_number = next_block_number_to_create;
    data_chain_compressor.AddDataChainBlock(DataChainCompressor::UncompressedBlock{
        std::move(created_block->second),
        {data_chain_epoch_number, created_block->first, block_number}});

    // And increment the block number for the next block.
    next_block_number_to_create++;
  }

  // Dequeue and publish any compressed data chain blocks.
  data_chain_compressor.CollectCompressedBlocks(
      [&](auto&& compressed_block) { PublishNewBlock(std::move(compressed_block)); });

  // See if our latest pending block has timed out waiting for quorum.
  if (!published_block_chain.empty() && pending_blocks.count(published_block_chain.size() - 1)) {
    const PendingDataChainBlock& latest_block = pending_blocks.at(published_block_chain.size() - 1);
    auto now = RealClock::now();
    if (latest_block.status == ProposedBlockStatus::WAITING_FOR_AVAILABILITY_QUORUM &&
        now > latest_block.publish_time +
                chain_parameters.local_parameters.data_chain_heartbeat_timeout &&
        now >
            last_heartbeat_time + chain_parameters.local_parameters.data_chain_heartbeat_timeout) {
      // Our latest block is still waiting for quorum. Send out a heartbeat which includes the
      // number of data chain blocks we have published, so that other peers know how much they
      // need to request.
      DataChain::DataChainHeartbeat heartbeat;
      heartbeat.data_chain_id = data_chain_id;
      heartbeat.chain_height = published_block_chain.size();
      protocol_outgoing_router.BroadcastMessageToAllPeers(heartbeat);

      spdlog::info("{} sending data chain heartbeat for {}, height {}.",
                   AddressToHexString(our_public_keys.GetAddress()), data_chain_id,
                   heartbeat.chain_height);
      last_heartbeat_time = now;
    }
  }
}

void DataChainProposer::ReceivedProofOfHeadCommitment(
    const DataChain::ProofOfHeadCommitment& proof_of_head_commitment) {
  if (proof_of_head_commitment.head_commitment.data_chain_id != data_chain_id) {
    // This is for the wrong data chain.
    return;
  }

  if (!pending_blocks.count(proof_of_head_commitment.head_commitment.data_chain_height - 1)) {
    // This is a proof for a head commitment we are not expecting or have already committed.
    return;
  }

  PendingDataChainBlock& pending_block =
      pending_blocks.at(proof_of_head_commitment.head_commitment.data_chain_height - 1);
  if (pending_block.status != ProposedBlockStatus::WAITING_FOR_AVAILABILITY_QUORUM) {
    // This block is no longer waiting for availability quorum.
    return;
  }

  if (proof_of_head_commitment.head_commitment != pending_block.head_commitment) {
    // This is not the head commitment we were expecting.
    spdlog::warn("Received unexpected proof of head commitment from {}: {} vs {}.",
                 AddressToHexString(proof_of_head_commitment.signature.signer),
                 proof_of_head_commitment.head_commitment, pending_block.head_commitment);
    return;
  }

  if (!epoch_data.IsInCommittee(proof_of_head_commitment.signature.signer)) {
    // This signer is not in the current committee.
    spdlog::warn("Received proof of head commitment from {} who is not in epoch {}.",
                 AddressToHexString(proof_of_head_commitment.signature.signer),
                 data_chain_epoch_number);
    return;
  }

  if (pending_block.received_proofs.count(proof_of_head_commitment.signature.signer)) {
    // We already have a proof from this signer.
    return;
  }

  // Add the proof.
  pending_block.received_proofs.emplace(proof_of_head_commitment.signature.signer,
                                        proof_of_head_commitment.signature);

  std::uint64_t sum_of_signer_votes = 0;
  for (const auto& [signer, _] : pending_block.received_proofs) {
    sum_of_signer_votes += epoch_data.GetNumVotes(signer.address);
  }

  if (sum_of_signer_votes >= kTwoFPlusOneVotes) {
    // We have enough commitments to aggregate into a quorum, but we have not verified each
    // commitment yet. Create a quorum signature from the unvalidated commitments, which will itself
    // validate all of the commitments.
    std::vector<PartialSignature> signatures;
    for (const auto& [_, signature] : pending_block.received_proofs) {
      signatures.emplace_back(signature);
    }
    std::vector<Address> invalid_signatures;
    Optional<QuorumSignature> quorum_signature =
        QuorumSignature::CreateQuorumSignatureFromUnvalidatedSignatures(
            epoch_data, pending_block.head_commitment.GetMessageHash(), signatures,
            invalid_signatures);
    if (!quorum_signature) {
      // At least one of the signatures was invalid. Remove the invalid ones and then wait for more
      // commitments.
      for (const auto& invalid_signer : invalid_signatures) {
        pending_block.received_proofs.erase(invalid_signer);
      }
      return;
    }

    // We have an availability quorum. Create the AdvanceDataChainTransaction which will advance
    // this data chain.
    pending_block.quorum_time = RealClock::now();
    pending_block.status = ProposedBlockStatus::WAITING_FOR_CONSENSUS;
    spdlog::debug(
        "Received quorum on data chain availability for data chain {} for height {} after {} "
        "millisends.",
        data_chain_id, pending_block.head_commitment.data_chain_height,
        DurationToUnixMillis(*pending_block.quorum_time - pending_block.publish_time));

    AdvanceDataChainTransaction advance_data_chain_transaction;
    advance_data_chain_transaction.head_commitment = pending_block.head_commitment;
    advance_data_chain_transaction.quorum_signature = *quorum_signature;

    // And send this off for consensus.
    emit_consensus_transaction(advance_data_chain_transaction);
    kDataChainBlocksPublishedReachedQuorum.Increment();
  }
}

void DataChainProposer::PublishNewBlock(DataChainCompressor::CompressedBlock compressed_block) {
  RELEASE_ASSERT(our_private_keys.GetAddress() == our_public_keys.GetAddress());

  // Create the new block.
  DataChain::BlockView new_block;
  new_block.block_number = compressed_block.metadata.block_number;
  new_block.data = std::move(compressed_block.data);
  new_block.data_chain_id = data_chain_id;
  if (published_block_chain.empty()) {
    new_block.parent_hash = ZeroHash();
  } else {
    new_block.parent_hash = published_block_chain.back().block_hash;
  }
  new_block.data_chain_block_resources = compressed_block.metadata.data_chain_block_resources;
  new_block.total_resources_committed =
      total_resources_published + new_block.data_chain_block_resources;

  // Calculate the block hash.
  new_block.block_hash = new_block.CalculateHash();

  // Sign the block hash.
  new_block.signature =
      ecdsa::CreateSignature(new_block.block_hash, our_private_keys.GetECDSAPrivateKey());

  spdlog::debug(
      "{} publishing new data chain block {} on data chain {} at block number {}, data size {}, "
      "resources {}",
      AddressToHexString(our_private_keys.GetAddress()), HashToHexString(new_block.block_hash),
      new_block.data_chain_id, new_block.block_number, new_block.data.size(),
      new_block.data_chain_block_resources);

  // Tell the mempool that we have locally proposed this data chain block.
  mempool.OnDataChainBlockCreated(mempool_proposer_thread, new_block.block_hash);

  // Serialise the new block.
  ByteSpanConst serialised_block = smash::SerialiseToBuffer(new_block);

  // And save this block into the storage database.
  storage_database.SetData(
      StorageKey::KeyFromHash(StorageKeyType::DATA_CHAIN_BLOCK, new_block.block_hash),
      serialised_block);

  // And then serialise the serialised block, so that the receiver can just read off a serialised
  // byte span.
  std::vector<std::uint8_t> message_to_broadcast = smash::SerialiseToVector(serialised_block);

  // Broadcast the new block to all connected peers including us.
  for (const auto& peer : protocol_outgoing_router.GetAllConnectedPeers()) {
    data_network.TrySendToPeer(peer, message_to_broadcast);
  }
  data_network.FlushMessages();

  published_block_chain.emplace_back(PublishedBlock{new_block.block_hash,
                                                    new_block.data_chain_block_resources,
                                                    new_block.total_resources_committed});
  published_block_hashes.emplace(new_block.block_hash, new_block.block_number);
  total_resources_published += new_block.data_chain_block_resources;
  kDataChainBlocksPublished.Increment();
  kDataChainBytesPublished.Increment(compressed_block.data.size());

  // Create the head commitment for the new block.
  DataChain::HeadCommitment head_commitment;
  head_commitment.data_chain_id = data_chain_id;
  head_commitment.data_chain_height = new_block.block_number + 1;
  {
    std::size_t num_blocks_to_include =
        std::min(chain_parameters.protocol_parameters.maximum_advanceable_data_chain_blocks,
                 published_block_chain.size());
    for (DataChainBlockNumber block_number = published_block_chain.size() - num_blocks_to_include;
         block_number < published_block_chain.size(); block_number++) {
      const auto& published_block = published_block_chain[block_number];
      head_commitment.head_blocks.emplace_back(DataChain::HeadCommitment::HeadBlock{
          published_block.block_hash, published_block.data_chain_block_resources,
          published_block.total_resources_committed});
    }
  }

  // Add this block to our pending blocks.
  PendingDataChainBlock pending_block;
  pending_block.status = ProposedBlockStatus::WAITING_FOR_AVAILABILITY_QUORUM;
  pending_block.head_commitment = head_commitment;
  pending_block.publish_time = RealClock::now();
  RELEASE_ASSERT(!pending_blocks.count(published_block_chain.size() - 1));
  pending_blocks.emplace(published_block_chain.size() - 1, pending_block);
}

}  // namespace somnia