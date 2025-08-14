#pragma once

#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/common.h"
#include "somnia/node/node_actor_manager.h"

namespace somnia {

// This is the entry point for a node/validator.
struct Node {
public:
  Node(const ChainParameters& chain_parameters, const crypto::PrivateKeys& our_private_keys);

  bool NodeShouldContinueRunning() const;
  void ConnectToPeer(const Address& address, const std::string& hostname,
                     std::uint16_t protocol_port, std::uint16_t data_port);
  StorageDatabase& GetStorageDatabase();
  const EpochManager& GetEpochManager();

private:
  ChainParameters chain_parameters;
  EpochManager epoch_manager{chain_parameters};
  NodeActorManager node_actor_manager;
  crypto::PublicKeys our_public_keys;
};

}  // namespace somnia