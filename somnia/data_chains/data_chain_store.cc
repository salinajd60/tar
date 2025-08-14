#include "somnia/data_chains/data_chain_store.h"

namespace somnia {

DataChainStore::DataChainStore(ChainParameters chain_parameters, StorageDatabase& storage_database,
                               ProtocolOutgoingRouter& protocol_outgoing_router,
                               const EpochManager& epoch_manager,
                               const crypto::PrivateKeys& our_private_keys)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, protocol_outgoing_router{protocol_outgoing_router}
, epoch_manager{epoch_manager}
, our_private_keys{our_private_keys} {}

bool DataChainStore::HasDataChain(const DataChainId& data_chain_id) const {
  return data_chains.count(data_chain_id);
}

std::size_t DataChainStore::GetBlockchainHeight(const DataChainId& data_chain_id) {
  return GetDataChain(data_chain_id).GetBlockchainHeight();
}

void DataChainStore::RequestBlocksUpToHeight(const DataChainId& data_chain_id, std::size_t height) {
  if (DataChain* data_chain = TryGetDataChain(data_chain_id)) {
    data_chain->RequestBlocksUpToHeight(height);
  }
}

void DataChainStore::ReceiveDataChainHeartbeat(const DataChain::DataChainHeartbeat& heartbeat) {
  if (DataChain* data_chain = TryGetDataChain(heartbeat.data_chain_id)) {
    data_chain->ReceiveDataChainHeartbeat(heartbeat);
  }
}

void DataChainStore::ReceivedDataChainBlockRequest(const DataChain::DataChainBlockRequest& request,
                                                   PeerNetworkTransportInterface& data_network) {
  if (DataChain* data_chain = TryGetDataChain(request.data_chain_id)) {
    data_chain->ReceivedDataChainBlockRequest(request, data_network);
  }
}

void DataChainStore::ReceivedBlock(DataChain::BlockView block) {
  DEBUG_ASSERT(block.Validate());
  DataChain* data_chain = TryGetDataChain(block.data_chain_id);
  if (!data_chain) {
    // We have not created this data chain yet.
    if (block.data_chain_id.data_chain_epoch_number < minimum_epoch_number_to_receive) {
      // We do not require blocks from this epoch number any more.
      return;
    }

    // Create the data chain.
    CreateDataChain(block.data_chain_id);
    data_chain = &GetDataChain(block.data_chain_id);
  }

  data_chain->ReceivedBlock(std::move(block));
}

void DataChainStore::CreateDataChain(const DataChainId& data_chain_id) {
  RELEASE_ASSERT(!data_chains.count(data_chain_id));
  spdlog::info("Node {} creating data chain {}", AddressToHexString(our_private_keys.GetAddress()),
               data_chain_id);
  data_chains.emplace(data_chain_id,
                      std::make_unique<DataChain>(chain_parameters, storage_database,
                                                  protocol_outgoing_router, epoch_manager,
                                                  data_chain_id, our_private_keys));
}

void DataChainStore::FinishedLoadingDataChainBlocksFromEpoch(EpochNumber epoch_number) {
  // We have finished loading all data chain blocks for this epoch. Garbage collect all data chains
  // from older epochs (we don't remove all data chains upto this epoch because other nodes may wish
  // to request data chain blocks from an epoch which we have finished).
  if (epoch_number > chain_parameters.local_parameters.num_epochs_to_keep_data_chains) {
    std::vector<DataChainId> data_chains_to_remove;
    for (const auto& [data_chain_id, _] : data_chains) {
      if (data_chain_id.data_chain_epoch_number <=
          epoch_number - chain_parameters.local_parameters.num_epochs_to_keep_data_chains) {
        data_chains_to_remove.emplace_back(data_chain_id);
      }
    }
    for (const auto& data_chain_id : data_chains_to_remove) {
      data_chains.erase(data_chain_id);
    }
    spdlog::info("Garbage collecting {} data chains up to epoch {}", data_chains_to_remove.size(),
                 epoch_number - chain_parameters.local_parameters.num_epochs_to_keep_data_chains);
  }

  // And stop receiving blocks for data chains under the next epoch.
  minimum_epoch_number_to_receive = epoch_number + 1;
}

DataChain* DataChainStore::TryGetDataChain(const DataChainId& data_chain_id) {
  auto it = data_chains.find(data_chain_id);
  if (it == data_chains.end()) {
    return nullptr;
  }
  return it->second.get();
}

DataChain& DataChainStore::GetDataChain(const DataChainId& data_chain_id) {
  auto it = data_chains.find(data_chain_id);
  if (it == data_chains.end()) {
    RELEASE_ASSERT(false);
  }
  return *it->second;
}

}  // namespace somnia