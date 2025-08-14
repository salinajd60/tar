#include "somnia/node/node.h"

namespace somnia {

Node::Node(const ChainParameters& chain_parameters, const crypto::PrivateKeys& our_private_keys)
: chain_parameters{chain_parameters}
, node_actor_manager{chain_parameters, our_private_keys, epoch_manager}
, our_public_keys{our_private_keys.GetPublicKeys()} {
  // Validate the chain parameters.
  chain_parameters.ValidateParameters();
}

bool Node::NodeShouldContinueRunning() const {
  return node_actor_manager.boostrap_actor.NodeShouldContinueRunning();
}

void Node::ConnectToPeer(const Address& address, const std::string& hostname,
                         std::uint16_t protocol_port, std::uint16_t data_port) {
  node_actor_manager.peer_network_actor.BlockingSend(
      ExplicitConnectToPeerMessage{address, hostname, protocol_port, data_port});
}

StorageDatabase& Node::GetStorageDatabase() {
  // TODO remove this!
  return node_actor_manager.storage_database;
}

const EpochManager& Node::GetEpochManager() {
  return epoch_manager;
}

}  // namespace somnia