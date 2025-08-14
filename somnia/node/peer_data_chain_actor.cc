#include "somnia/node/peer_data_chain_actor.h"

#include "node_actor_manager.h"
#include "somnia/lib/common_basic.h"

namespace somnia {

PeerDataChainActorShard::PeerDataChainActorShard(const std::string& actor_name,
                                                 NodeActorManager& node_actor_manager,
                                                 StorageDatabase& storage_database,
                                                 const ChainParameters& chain_parameters,
                                                 const crypto::PrivateKeys& our_private_keys,
                                                 const Address& our_address,
                                                 const EpochManager& epoch_manager)
: Actor(actor_name,
        chain_parameters.local_parameters.actor_queue_parameters.max_in_peer_data_chain_input_queue)
, node_actor_manager{node_actor_manager}
, chain_parameters{chain_parameters}
, storage_database{storage_database}
, protocol_outgoing_router{our_address,
                           node_actor_manager.protocol_network.GetAsyncProtocolNetwork()}
, data_chain_store{chain_parameters, storage_database, protocol_outgoing_router, epoch_manager,
                   our_private_keys}
, our_address{our_address} {
  SetTickInterval(std::chrono::milliseconds(1));
}

void PeerDataChainActorShard::Tick() {
  // Flush the outgoing messages.
  protocol_outgoing_router.FlushMessages();
}

void PeerDataChainActorShard::ProcessInput(PeerDataChainActorInput&& input) {
  Match(
      std::move(input),
      [&](DataChain::DataChainHeartbeat&& message) {
        data_chain_store.ReceiveDataChainHeartbeat(message);
      },
      [&](DataChain::DataChainBlockRequest&& message) {
        data_chain_store.ReceivedDataChainBlockRequest(
            message, node_actor_manager.data_network.GetAsyncDataNetwork());
      },
      [&](DataChainBlockReceived&& message) {
        // Deserialise the block.
        DataChain::BlockView block;
        if (!smash::DeserialiseFromBuffer(message.serialised_block, block)) {
          // This was an invalid block. Drop it.
          return;
        }

        // Validate the block.
        if (!block.Validate()) {
          return;
        }

        // Store the block ourselves.
        data_chain_store.ReceivedBlock(block);
      },
      [&](FinishedLoadingDataChainBlocksFromEpochMessage&& message) {
        data_chain_store.FinishedLoadingDataChainBlocksFromEpoch(message.epoch_number);
      });
}

PeerDataChainActor::PeerDataChainActor(NodeActorManager& node_actor_manager,
                                       StorageDatabase& storage_database,
                                       const ChainParameters& chain_parameters,
                                       const crypto::PrivateKeys& our_private_keys,
                                       const Address& our_address,
                                       const EpochManager& epoch_manager)
: ShardedActor("peer_dc", 4, node_actor_manager, storage_database, chain_parameters,
               our_private_keys, our_address, epoch_manager) {}

Optional<std::size_t> PeerDataChainActor::GetShardIndex(const PeerDataChainActorInput& input) {
  Optional<DataChainId> data_chain_id = Match(
      input,
      [&](const DataChain::DataChainHeartbeat& message) -> Optional<DataChainId> {
        return message.data_chain_id;
      },
      [&](const DataChain::DataChainBlockRequest& message) -> Optional<DataChainId> {
        return message.data_chain_id;
      },
      [&](const DataChainBlockReceived& message) -> Optional<DataChainId> {
        // Deserialise the block.
        DataChain::BlockView block;
        if (!smash::DeserialiseFromBuffer(message.serialised_block, block)) {
          // This was an invalid block. Drop it.
          return DataChainId{};
        }

        return block.data_chain_id;
      },
      [&](const FinishedLoadingDataChainBlocksFromEpochMessage&) -> Optional<DataChainId> {
        // This message goes to all shards.
        return std::nullopt;
      });
  if (!data_chain_id) {
    // Send this message to all shards.
    return std::nullopt;
  }

  // Shard based on the data chain owner.
  std::uint64_t shard_index;
  static_assert(sizeof(shard_index) <= sizeof(data_chain_id->data_chain_owner));
  memcpy(&shard_index, &data_chain_id->data_chain_owner, sizeof(shard_index));
  return shard_index;
}

}  // namespace somnia