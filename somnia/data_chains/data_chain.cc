#include "somnia/data_chains/data_chain.h"

#include "somnia/state/transaction_encoding.h"
#include "somnia/transport/peer_network.h"

namespace somnia {

inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainBlocksCommitted{
    "data_chain_blocks_committed"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kDataChainBytesCommitted{
    "data_chain_bytes_committed"};

Hash DataChain::BlockView::CalculateHash() const {
  return smash::HashMessage<"data_chain_block">(data_chain_id, block_number, parent_hash,
                                                data_chain_block_resources,
                                                total_resources_committed, data);
}

bool DataChain::BlockView::Validate() const {
  if (CalculateHash() != block_hash) {
    spdlog::warn("Received data chain block with mismatched hashes. block said {}, actually {}",
                 HashToHexString(block_hash), HashToHexString(CalculateHash()));
    return false;
  }

  Optional<Address> signer = ecdsa::RecoverAddressFromSignature(block_hash, signature);
  if (!signer || *signer != data_chain_id.data_chain_owner) {
    return false;
  }

  return true;
}

DataChain::DataChain(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
                     ProtocolOutgoingRouter& protocol_outgoing_router,
                     const EpochManager& epoch_manager, const DataChainId& data_chain_id,
                     const crypto::PrivateKeys& our_private_keys)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, protocol_outgoing_router{protocol_outgoing_router}
, epoch_manager{epoch_manager}
, data_chain_id{data_chain_id}
, our_private_keys{our_private_keys} {
  // See if we have started this data chain before.
  if (storage_database.HasData(
          StorageKey::HashCombinedKey(StorageKeyType::STARTED_PEER_DATA_CHAINS, data_chain_id))) {
    if (epoch_manager.HasEpoch(data_chain_id.data_chain_epoch_number) &&
        epoch_manager.GetEpoch(data_chain_id.data_chain_epoch_number)
            .IsInCommittee(our_private_keys.GetAddress())) {
      spdlog::info(
          "Node has previously started peer data chain {}. It will not sign any more head "
          "commitments for it.",
          data_chain_id);
    }
    can_sign_head_commitments = false;
  }

  // We only need to decompress & decode blocks to check blocked senders, so avoid allocating
  // decompressor memory when there are no blocked senders as in the majority of cases
  if (!chain_parameters.local_parameters.blocked_senders.empty()) {
    data_chain_decompressor.emplace();
  }

  // Then remember we have started it.
  storage_database.SetSmashData(
      StorageKey::HashCombinedKey(StorageKeyType::STARTED_PEER_DATA_CHAINS, data_chain_id), true);
}

const DataChainId& DataChain::GetDataChainId() const {
  return data_chain_id;
}

bool DataChain::IsSigningHeadCommitments() const {
  return can_sign_head_commitments;
}

std::size_t DataChain::GetBlockchainHeight() const {
  return committed_block_chain.size();
}

const Hash& DataChain::GetCommittedBlockHash(DataChainBlockNumber block_number) const {
  RELEASE_ASSERT(block_number < GetBlockchainHeight());
  return committed_block_chain[block_number].block_hash;
}

Optional<DataChain::BlockHeader> DataChain::GetBlockHeader(const Hash& block_hash) {
  auto it = received_blocks.find(block_hash);
  if (it == received_blocks.end()) {
    return std::nullopt;
  } else {
    return it->second;
  }
}

Optional<DataChain::ProofOfHeadCommitment>
DataChain::TryCreateHeadCommitment(std::size_t chain_height) {
  if (!can_sign_head_commitments) {
    // We have locally decided not to sign commitments to this chain.
    return std::nullopt;
  }

  if (chain_height > committed_block_chain.size()) {
    // We have not committed this chain height.
    return std::nullopt;
  }

  if (!epoch_manager.HasEpoch(data_chain_id.data_chain_epoch_number)) {
    // We do not have this epoch yet.
    return std::nullopt;
  }

  if (!epoch_manager.GetEpoch(data_chain_id.data_chain_epoch_number)
           .IsInCommittee(our_private_keys.GetAddress())) {
    // We are not part of this epoch.
    return std::nullopt;
  }

  // Create a head commitment.
  ProofOfHeadCommitment proof_of_head_commitment;
  proof_of_head_commitment.head_commitment.data_chain_id = data_chain_id;
  proof_of_head_commitment.head_commitment.data_chain_height = chain_height;

  // Include the last maximum_advanceable_data_chain_blocks blocks.
  std::size_t num_blocks_to_include =
      std::min(chain_parameters.protocol_parameters.maximum_advanceable_data_chain_blocks,
               committed_block_chain.size());
  for (DataChainBlockNumber block_number = committed_block_chain.size() - num_blocks_to_include;
       block_number < committed_block_chain.size(); block_number++) {
    const auto& committed_block = committed_block_chain[block_number];
    proof_of_head_commitment.head_commitment.head_blocks.emplace_back(HeadCommitment::HeadBlock{
        committed_block.block_hash, committed_block.data_chain_block_resources,
        committed_block.total_resources_committed});
  }

  // Sign the head commitment.
  proof_of_head_commitment.signature = PartialSignature::CreatePartialSignature(
      proof_of_head_commitment.head_commitment.GetMessageHash(), our_private_keys);

  return proof_of_head_commitment;
}

void DataChain::ReceivedBlock(BlockView input_block) {
  RELEASE_ASSERT(input_block.data_chain_id == data_chain_id);
  DEBUG_ASSERT(input_block.Validate());
  if (received_blocks.count(input_block.block_hash)) {
    // We already have this block.
    return;
  }

  // Save the block into the storage database.
  storage_database.SetSmashData(
      StorageKey::KeyFromHash(StorageKeyType::DATA_CHAIN_BLOCK, input_block.block_hash),
      input_block);

  // Store the block header in memory.
  BlockHeader block_header = BlockHeader::FromBlock(input_block);
  received_blocks.emplace(input_block.block_hash, block_header);

  // See if this is a conflicting block to one we have locally.
  if (block_header.block_number < committed_block_chain.size()) {
    // This is a block height we have already committed.
    if (block_header.block_hash != committed_block_chain[block_header.block_number].block_hash) {
      OnBlockConflict(block_header.block_hash,
                      committed_block_chain[block_header.block_number].block_hash);
      return;
    } else {
      // We already have exactly this block.
      return;
    }
  } else if (uncommitted_blocks.count(block_header.block_number)) {
    // We already have a block for this height.
    if (uncommitted_blocks.at(block_header.block_number) != block_header.block_hash) {
      OnBlockConflict(block_header.block_hash, uncommitted_blocks.at(block_header.block_number));
      return;
    } else {
      // We already have exactly this block.
      return;
    }
  }

  // Add this block to our uncommitted blocks.
  RELEASE_ASSERT(!uncommitted_blocks.count(block_header.block_number));
  uncommitted_blocks.emplace(block_header.block_number, block_header.block_hash);

  // See if this lets us advance our committed blockchain.
  while (true) {
    std::size_t next_block_number = committed_block_chain.size();
    auto it = uncommitted_blocks.find(next_block_number);
    if (it == uncommitted_blocks.end()) {
      // We don't have a block at the next height.
      break;
    }

    // We have a block at this height, check the parent.
    const BlockHeader& next_block = received_blocks.at(it->second);
    if (committed_block_chain.empty()) {
      // This is the first block.
      if (next_block.parent_hash != ZeroHash()) {
        OnBadBlockParent(std::nullopt, next_block);
        return;
      }

      if (next_block.total_resources_committed != next_block.data_chain_block_resources) {
        OnBadTotalGas(std::nullopt, next_block);
        return;
      }
    } else {
      // This is not the first block. Check the parent.
      const BlockHeader& parent_block = received_blocks.at(committed_block_chain.back().block_hash);
      if (next_block.parent_hash != parent_block.block_hash) {
        // The next block has the wrong parent.
        OnBadBlockParent(parent_block, next_block);
        return;
      }

      // See if this block's total gas committed matches what we expect.
      if (next_block.total_resources_committed !=
          parent_block.total_resources_committed + next_block.data_chain_block_resources) {
        OnBadTotalGas(parent_block, next_block);
        return;
      }
    }

    // See if this block contains transactions from a blocked address
    if (!CheckBlockedAddress(block_header, input_block)) {
      can_sign_head_commitments = false;
      return;
    }

    // This block has the correct parent. Commit it.
    CommittedBlock committed_block;
    committed_block.block_hash = next_block.block_hash;
    committed_block.data_chain_block_resources = next_block.data_chain_block_resources;
    committed_block.total_resources_committed = next_block.total_resources_committed;
    committed_block_chain.emplace_back(committed_block);
    uncommitted_blocks.erase(next_block.block_number);
    kDataChainBlocksCommitted.Increment();
    kDataChainBytesCommitted.Increment(next_block.data_size);

    // If we are in this epoch, sign a commitment to this new blockchain height, sending it to the
    // chain owner.
    Optional<ProofOfHeadCommitment> proof_of_head_commitment =
        TryCreateHeadCommitment(committed_block_chain.size());
    if (proof_of_head_commitment) {
      protocol_outgoing_router.SendMessageToPeer(data_chain_id.data_chain_owner,
                                                 *proof_of_head_commitment);

      // And flush this message, as this is the latency hot path.
      protocol_outgoing_router.FlushMessagesToPeer(data_chain_id.data_chain_owner);
    }
  }

  // Make sure we have requested at least up to this block height.
  RequestBlocksUpToHeight(block_header.block_number + 1);
}

void DataChain::ReceiveDataChainHeartbeat(const DataChainHeartbeat& heartbeat) {
  RELEASE_ASSERT(heartbeat.data_chain_id == data_chain_id);
  spdlog::info(
      "Received data chain heartbeat on data chain {} for height {}. Locally "
      "committed {}.",
      data_chain_id, heartbeat.chain_height, GetBlockchainHeight());

  // Make sure we at least have this many blocks.
  RequestBlocksUpToHeight(heartbeat.chain_height);
}

void DataChain::ReceivedDataChainBlockRequest(const DataChainBlockRequest& request,
                                              PeerNetworkTransportInterface& data_network) {
  RELEASE_ASSERT(request.data_chain_id == data_chain_id);

  // A peer has told us that they are missing this data chain block.
  if (request.block_number >= committed_block_chain.size()) {
    // This is not a block number we have committed yet.
    return;
  }

  // Get the block hash at this number.
  const Hash& block_hash = committed_block_chain[request.block_number].block_hash;

  // Then get the serialised block from the storage database, which must exist.
  static thread_local std::string serialised_block;
  storage_database.GetDataChecked(
      StorageKey::KeyFromHash(StorageKeyType::DATA_CHAIN_BLOCK, block_hash), serialised_block);

  // And then serialise the serialised block, so that the receiver can just read off a serialised
  // byte span.
  std::vector<std::uint8_t> message_to_broadcast = smash::SerialiseToVector(serialised_block);

  // Then send this to the peer over the data network.
  data_network.TrySendToPeer(request.from, std::move(message_to_broadcast));
  data_network.FlushMessages();
}

void DataChain::RequestBlocksUpToHeight(std::size_t height) {
  // We want to limit the number of blocks we request at once, so that we do not overload the
  // data chain process.
  height = std::min(
      height,
      committed_block_chain.size() +
          chain_parameters.local_parameters.throttler_parameters.max_data_chain_block_requests);
  std::uint64_t num_requested_blocks = 0;
  for (std::size_t block_number =
           std::max(requested_blockchain_height, committed_block_chain.size());
       block_number < height; block_number++) {
    if (uncommitted_blocks.count(block_number)) {
      // We already have this block.
      continue;
    }

    // Request this block from the data chain owner, as well as a number of other peers, chosen at
    // random from the connected peers.
    static thread_local std::vector<Address> peers_to_request_from;
    peers_to_request_from.clear();
    peers_to_request_from.emplace_back(data_chain_id.data_chain_owner);
    const auto& connected_peers = protocol_outgoing_router.GetAllConnectedPeers();
    for (std::size_t i = 0;
         i < chain_parameters.local_parameters.num_peers_to_request_data_chain_blocks &&
         i < connected_peers.size();
         i++) {
      peers_to_request_from.emplace_back(
          connected_peers[RandomInteger<std::size_t>(0, connected_peers.size() - 1)]);
    }

    DataChainBlockRequest request;
    request.from = our_private_keys.GetAddress();
    request.data_chain_id = data_chain_id;
    request.block_number = block_number;
    num_requested_blocks++;
    protocol_outgoing_router.BroadcastMessageToPeers(peers_to_request_from, request);

    // And mark that we have requested it.
    requested_blockchain_height = block_number + 1;
  }

  if (num_requested_blocks > 0) {
    spdlog::info("Node {} requesting {} blocks on data chain {}",
                 AddressToHexString(our_private_keys.GetAddress()), num_requested_blocks,
                 data_chain_id);
  }
}

void DataChain::OnBlockConflict(Hash a_hash, Hash b_hash) {
  const BlockHeader& a = received_blocks.at(a_hash);
  const BlockHeader& b = received_blocks.at(b_hash);
  RELEASE_ASSERT(a.block_number == b.block_number);
  RELEASE_ASSERT(a.block_hash != b.block_hash);
  spdlog::warn("Received conflicting block hashes on {} data chain, height {}. {} vs {}.",
               data_chain_id, a.block_number, HashToHexString(a.block_hash),
               HashToHexString(b.block_hash));
  can_sign_head_commitments = false;
}

void DataChain::OnBadBlockParent(Optional<const BlockHeader&> parent_block,
                                 const BlockHeader& block) {
  spdlog::warn(
      "Bad block parent on {} data chain on {} block. Expected parent {} but got {} on block {}",
      data_chain_id, HashToHexString(block.block_hash),
      parent_block ? parent_block->block_hash : ZeroHash(), block.parent_hash, block.block_hash);
  can_sign_head_commitments = false;
}

void DataChain::OnBadTotalGas(Optional<const BlockHeader&> parent_block, const BlockHeader& block) {
  spdlog::warn(
      "Bad block total gas on {} data chain on {} block. Parent total gas {}, new total gas {} and "
      "block gas {}",
      data_chain_id, HashToHexString(block.block_hash),
      parent_block ? parent_block->total_resources_committed : FrontendResources{},
      block.total_resources_committed, block.data_chain_block_resources);
  can_sign_head_commitments = false;
}

bool DataChain::CheckBlockedAddress(const BlockHeader& block_header, const BlockView& input_block) {
  const std::vector<Address>& blocked_senders = chain_parameters.local_parameters.blocked_senders;
  if (blocked_senders.empty()) {
    // We are not running with any blocked senders, so we do not need to decompress or decode the
    // data chain payloads to check for blocked senders.
    return true;
  }
  // Decompress the block
  std::vector<std::uint8_t> decompressed_data;
  if (!data_chain_decompressor->AddDataChainBlock(
          input_block.data_chain_id, input_block.data,
          input_block.data_chain_block_resources.uncompressed_bytes, decompressed_data)) {
    spdlog::warn("Failed to decompress {} block on {} data chain",
                 HashToHexString(block_header.block_hash), data_chain_id);
    return false;
  }

  // Decode the block into transaction bundles
  smash::SmashDecoder transaction_decoder{decompressed_data};
  ByteSpanConst encoded_transaction_bundle;
  while (transaction_decoder.TryRead(encoded_transaction_bundle)) {
    switch (TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle)) {
    case TransactionBundleType::TRANSACTION_BATCH:
      // Batches are not yet supported, but may still contain a blocked address
      return false;
    case TransactionBundleType::SINGLE_TRANSACTION: {
      TransactionView transaction;
      if (!TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
              chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
              encoded_transaction_bundle, {}, transaction)) {
        spdlog::warn("Invalid transaction on {} data chain on {} block", data_chain_id,
                     HashToHexString(block_header.block_hash));
        return false;
      }
      if (VectorContainsElement(blocked_senders, transaction.from)) {
        spdlog::warn("Blocked sender on {} data chain on {} block. Address {}", data_chain_id,
                     HashToHexString(block_header.block_hash), transaction.from);
        return false;
      }
      break;
    }
    }
  }
  return true;
}

}  // namespace somnia