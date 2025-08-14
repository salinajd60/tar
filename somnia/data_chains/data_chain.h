#pragma once

#include "somnia/data_chains/data_chain_compressor.h"
#include "somnia/data_chains/data_chain_id.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/address.h"
#include "somnia/lib/int256.h"
#include "somnia/parameters/parameters.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/state/block.h"
#include "somnia/state/transaction.h"
#include "somnia/storage/storage_database.h"

namespace somnia {

// A DataChain is a blockchain consisting of payload data, where there is only a single valid
// proposer, and no consensus over the head of the chain. That proposer can choose to fork their
// blockchain should they wish.
//
// The Somnia L1 then itself reaches consensus on the head of each data chain, for each validator.
// If a validator decides to misbehave and fork their data chain, the somnia L1 will simply not
// reach consensus on the head of it's chain, leaving it out.
//
// The Somnia L1 data is then the union of all of it's validator's data chains.
struct DataChain {
  // This is the canonical block data for a data chain block.
  struct BlockView {
    DataChainId data_chain_id;
    DataChainBlockNumber block_number = 0;
    Hash parent_hash;
    Hash block_hash;
    FrontendResources data_chain_block_resources;
    // This is the total resources from all data chain blocks including this one.
    FrontendResources total_resources_committed;
    ecdsa::Signature signature;
    ByteSpanConst data;

    auto CollectProperties() const {
      return smash::Properties(
          data_chain_id, block_number, parent_hash, block_hash, signature,
          smash::Tombstone<std::uint64_t>(), data, smash::Tombstone<std::uint64_t>(),
          smash::Tombstone<smash::TombstonedStruct>(), smash::Tombstone<smash::TombstonedStruct>(),
          data_chain_block_resources, total_resources_committed);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(
          output,
          "DataChainBlock(id: {}, block_number: {}, parent_hash: {}, block_hash: {}, "
          "block_resources: {}, total_resources_committed: {}, signature: {}, data: {}",
          data_chain_id, block_number, parent_hash, block_hash, data_chain_block_resources,
          total_resources_committed, signature, data);
    }

    Hash CalculateHash() const;
    bool Validate() const;
  };

  // This is information stored locally, in memory, about a data chain block. We store the actual
  // canonical blocks in the blob store (keyed by `block_hash`).
  struct BlockHeader {
    DataChainId data_chain_id;
    DataChainBlockNumber block_number;
    Hash parent_hash;
    Hash block_hash;
    std::uint64_t data_size;
    FrontendResources data_chain_block_resources;
    FrontendResources total_resources_committed;

    static BlockHeader FromBlock(const BlockView& block) {
      BlockHeader block_header;
      block_header.data_chain_id = block.data_chain_id;
      block_header.block_number = block.block_number;
      block_header.parent_hash = block.parent_hash;
      block_header.block_hash = block.block_hash;
      block_header.data_size = block.data.size();
      block_header.data_chain_block_resources = block.data_chain_block_resources;
      block_header.total_resources_committed = block.total_resources_committed;
      return block_header;
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(output, "BlockHeader(data_chain: {}, block_number: {}, hash: {})",
                            data_chain_id, block_number, HashToHexString(block_hash));
    }
  };

  // This is a message which a node can sign to prove that it has committed a particular data chain
  // head.
  struct HeadCommitment {
    struct HeadBlock {
      Hash block_hash;
      FrontendResources data_chain_block_resources;
      // This is the total resources from all data chain blocks including this one.
      FrontendResources total_resources_committed;

      auto CollectFixedProperties() const {
        return smash::FixedProperties(block_hash, data_chain_block_resources,
                                      total_resources_committed);
      }

      bool operator==(const HeadBlock& other) const = default;
    };

    DataChainId data_chain_id;
    std::uint64_t data_chain_height;
    // This is the last `maximum_advanceable_data_chain_blocks` blocks in the data chain, or all
    // blocks if the total height is under that number.
    std::vector<HeadBlock> head_blocks;

    auto CollectProperties() const {
      return smash::Properties(data_chain_id, data_chain_height, head_blocks);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(
          output, "HeadCommitment(data_chain_id: {}, data_chain_height: {}, head_blocks: {})",
          data_chain_id, data_chain_height, head_blocks.size());
    }

    bool operator==(const HeadCommitment& other) const {
      return data_chain_id == other.data_chain_id && data_chain_height == other.data_chain_height &&
          head_blocks == other.head_blocks;
    }

    Hash GetMessageHash() const {
      return smash::HashMessage<"head_commitment">(data_chain_id, data_chain_height, head_blocks);
    }
  };

  // This is a BLS signed head commitment. A data chain proposer can collect these commitments from
  // all nodes and create an aggregate quorum signature of this head commitment.
  struct ProofOfHeadCommitment {
    HeadCommitment head_commitment;
    PartialSignature signature;

    auto CollectProperties() const {
      return smash::Properties(head_commitment, signature);
    }
  };

  // If a data chain proposer has not received quorum for some time, they broadcast a heartbeat to
  // let peers know they are wanting commitments for this data chain height.
  struct DataChainHeartbeat {
    DataChainId data_chain_id;
    std::uint64_t chain_height;

    auto CollectProperties() const {
      return smash::Properties(data_chain_id, chain_height);
    }
  };

  // If a peer is missing a block at a given height, they send a request to the data chain owner for
  // this block. If the data chain owner does not respond, the peer can still fetch any committed
  // data chain blocks by using the storage database, so this is a best effort request, which the
  // data chain owner is incentivised to respond to as they will need enough peers to have their
  // block to reach quorum and advance their own data chain.
  struct DataChainBlockRequest {
    Address from;
    DataChainId data_chain_id;
    DataChainBlockNumber block_number;

    auto CollectProperties() const {
      return smash::Properties(from, data_chain_id, block_number);
    }
  };

  DataChain(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
            ProtocolOutgoingRouter& protocol_outgoing_router, const EpochManager& epoch_manager,
            const DataChainId& data_chain_id, const crypto::PrivateKeys& our_private_keys);

  // Prevent copying and moving.
  DataChain(const DataChain&) = delete;
  DataChain(DataChain&&) = delete;
  DataChain& operator=(const DataChain&) = delete;
  DataChain& operator=(DataChain&&) = delete;

  const DataChainId& GetDataChainId() const;
  bool IsSigningHeadCommitments() const;
  std::size_t GetBlockchainHeight() const;
  const Hash& GetCommittedBlockHash(DataChainBlockNumber block_number) const;
  Optional<BlockHeader> GetBlockHeader(const Hash& block_hash);
  Optional<ProofOfHeadCommitment> TryCreateHeadCommitment(std::size_t chain_height);
  // The caller must have validated this block.
  void ReceivedBlock(BlockView input_block);
  void ReceiveDataChainHeartbeat(const DataChainHeartbeat& heartbeat);
  void ReceivedDataChainBlockRequest(const DataChainBlockRequest& request,
                                     struct PeerNetworkTransportInterface& data_network);
  void RequestBlocksUpToHeight(std::size_t height);

private:
  struct CommittedBlock {
    Hash block_hash;
    FrontendResources data_chain_block_resources;
    FrontendResources total_resources_committed;
  };

  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  ProtocolOutgoingRouter& protocol_outgoing_router;
  const EpochManager& epoch_manager;
  DataChainId data_chain_id;
  crypto::PrivateKeys our_private_keys;
  std::vector<CommittedBlock> committed_block_chain;
  UnorderedMap<std::size_t, Hash> uncommitted_blocks;
  UnorderedMap<HashableHash, BlockHeader> received_blocks;
  // This is the number of blocks we have requested up to.
  std::size_t requested_blockchain_height = 0;
  UnorderedSet<HashableHash> requested_blocks;
  Optional<DataChainDecompressor> data_chain_decompressor;
  bool can_sign_head_commitments = true;

  void OnBlockConflict(Hash a_hash, Hash b_hash);
  void OnBadBlockParent(Optional<const BlockHeader&> parent_block, const BlockHeader& block);
  void OnBadTotalGas(Optional<const BlockHeader&> parent_block, const BlockHeader& block);
  bool CheckBlockedAddress(const BlockHeader& block_header, const BlockView& input_block);
};

}  // namespace somnia
