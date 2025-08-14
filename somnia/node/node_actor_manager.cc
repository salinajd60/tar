#include "somnia/node/node_actor_manager.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/lib/common_basic.h"

namespace somnia {

NodeActorManager::NodeActorManager(const ChainParameters& chain_parameters,
                                   const crypto::PrivateKeys& our_private_keys,
                                   EpochManager& epoch_manager)
: protocol_network{*this, chain_parameters, our_private_keys}
, data_network{*this, chain_parameters, our_private_keys}
, storage_database{chain_parameters.local_parameters.storage_database_directory,
                   StorageDatabaseParameters{
                       chain_parameters.protocol_parameters.storage_database_protocol_parameters,
                       chain_parameters.local_parameters.storage_database_local_parameters}}
, world_state{chain_parameters}
, execution_task_queue{chain_parameters}
, mempool{chain_parameters, our_private_keys.GetAddress(), world_state,
          protocol_network.GetAsyncProtocolNetwork()}
, consensus_actor{*this,
                  chain_parameters,
                  storage_database,
                  our_private_keys.GetAddress(),
                  our_private_keys,
                  epoch_manager}
, peer_data_chain_actor{*this,
                        storage_database,
                        chain_parameters,
                        our_private_keys,
                        our_private_keys.GetAddress(),
                        epoch_manager}
, backend_actor{*this,
                chain_parameters,
                storage_database,
                epoch_manager,
                history_state_subscriber,
                execution_task_queue,
                mempool,
                world_state,
                our_private_keys.GetAddress()}
, peer_network_actor{*this, chain_parameters, storage_database, epoch_manager,
                     our_private_keys.GetAddress()}
, data_chain_proposer_actor{*this,
                            chain_parameters,
                            storage_database,
                            our_private_keys,
                            our_private_keys.GetAddress(),
                            epoch_manager,
                            mempool}
, api_server_actor{*this,
                   chain_parameters,
                   storage_database,
                   history_state_subscriber,
                   execution_task_queue,
                   mempool,
                   world_state,
                   our_private_keys.GetPublicKeys()}
, storage_database_actor{*this, chain_parameters, our_private_keys.GetAddress(), storage_database}
, boostrap_actor{*this, chain_parameters, storage_database, our_private_keys, epoch_manager}
, transaction_sender_actor{*this, chain_parameters, execution_task_queue, mempool, our_private_keys}
, cuthbert_actor{*this, chain_parameters, storage_database, world_state} {
  RegisterActor(storage_database_actor);
  RegisterActor(consensus_actor);
  RegisterActor(peer_data_chain_actor);
  RegisterActor(backend_actor);
  RegisterActor(peer_network_actor);
  RegisterActor(data_chain_proposer_actor);
  RegisterActor(api_server_actor);
  RegisterActor(boostrap_actor);
  RegisterActor(transaction_sender_actor);
  RegisterActor(cuthbert_actor);

  // Start the networks.
  protocol_network.Start();
  data_network.Start();

  // Start the actors.
  StartActors();
}

NodeActorManager::~NodeActorManager() {
  // Stop the actors.
  StopActors();

  // Stop the networks.
  protocol_network.Stop();
  data_network.Stop();

  // Stop protocol sharing on the storage database, so that we can destroy the networks that it
  // uses.
  storage_database.StopProtocolSharing();
}

}  // namespace somnia