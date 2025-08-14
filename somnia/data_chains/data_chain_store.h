#pragma once

#include "somnia/data_chains/data_chain.h"
#include "somnia/lib/address.h"

namespace somnia {

// This class stores all of the data chains which this validator is aware of, including the ones it
// is proposing itself.
struct DataChainStore {
  DataChainStore(ChainParameters chain_parameters, StorageDatabase& storage_database,
                 ProtocolOutgoingRouter& protocol_outgoing_router,
                 const EpochManager& epoch_manager, const crypto::PrivateKeys& our_private_keys);
  NON_COPYABLE_OR_MOVABLE(DataChainStore);

  bool HasDataChain(const DataChainId& data_chain_id) const;
  std::size_t GetBlockchainHeight(const DataChainId& data_chain_id);
  void RequestBlocksUpToHeight(const DataChainId& data_chain_id, std::size_t height);
  void ReceiveDataChainHeartbeat(const DataChain::DataChainHeartbeat& heartbeat);
  void ReceivedDataChainBlockRequest(const DataChain::DataChainBlockRequest& request,
                                     PeerNetworkTransportInterface& data_network);
  void ReceivedBlock(DataChain::BlockView block);
  void CreateDataChain(const DataChainId& data_chain_id);
  void FinishedLoadingDataChainBlocksFromEpoch(EpochNumber epoch_number);

private:
  ChainParameters chain_parameters;
  StorageDatabase& storage_database;
  ProtocolOutgoingRouter& protocol_outgoing_router;
  const EpochManager& epoch_manager;
  crypto::PrivateKeys our_private_keys;
  EpochNumber minimum_epoch_number_to_receive = 0;
  UnorderedMap<DataChainId, std::unique_ptr<DataChain>> data_chains;

  DataChain* TryGetDataChain(const DataChainId& data_chain_id);
  DataChain& GetDataChain(const DataChainId& data_chain_id);
};

}  // namespace somnia