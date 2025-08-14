#include "somnia/node/data_chain_proposer_actor.h"

#include "node_actor_manager.h"
#include "somnia/storage/storage_key.h"

namespace somnia {

DataChainProposerActor::DataChainProposerActor(
    NodeActorManager& node_actor_manager, const ChainParameters& chain_parameters,
    StorageDatabase& storage_database, const crypto::PrivateKeys& our_private_keys,
    const Address& our_address, const EpochManager& epoch_manager, mempool::Mempool& mempool)
: Actor("dc_proposer",
        chain_parameters.local_parameters.actor_queue_parameters.max_in_peer_data_chain_input_queue)
, node_actor_manager{node_actor_manager}
, chain_parameters{chain_parameters}
, storage_database{storage_database}
, epoch_manager{epoch_manager}
, mempool{mempool}
, our_private_keys{our_private_keys}
, protocol_outgoing_router{our_address,
                           node_actor_manager.protocol_network.GetAsyncProtocolNetwork()} {
  SetTickInterval(std::chrono::milliseconds(1));
}

void DataChainProposerActor::Tick() {
  // Tick the proposer, if it exists.
  if (data_chain_proposer) {
    data_chain_proposer->Tick();
  }

  // Tick the proposer thread of the mempool.
  mempool.TickProposerThread(mempool_proposer_thread);

  // Flush the outgoing messages.
  protocol_outgoing_router.FlushMessages();
}

void DataChainProposerActor::ProcessInput(DataChainProposerActorInput&& input) {
  Match(
      std::move(input),
      [&](DataChain::ProofOfHeadCommitment&& message) {
        if (!data_chain_proposer ||
            data_chain_proposer->GetDataChainId() != message.head_commitment.data_chain_id) {
          // This commitment is not for the data chain which we are proposing.
          return;
        }

        data_chain_proposer->ReceivedProofOfHeadCommitment(message);
      },
      [&](DataChainProposerConsensusBlockReachedConsensus&& message) {
        if (data_chain_proposer) {
          data_chain_proposer->ConsensusBlockReachedConsensus(message.consensus_block);
        }
      },
      [&](DataChainProposerLedgerBlockExecuted&& message) {
        if (data_chain_proposer) {
          data_chain_proposer->LedgerBlockExecuted(message.ledger_block);
        }
      },
      [&](DataChainProposerMempoolMessage&& message) {
        mempool.ReceivedMessage(mempool_proposer_thread, message.from, std::move(message.message));
      },
      [&](EpochStartedMessage&& message) {
        if (data_chain_proposer) {
          // Stop the previous epoch's proposer.
          data_chain_proposer.reset();
        }

        spdlog::debug("Finalising proposer {}", message.epoch_number);
        RELEASE_ASSERT(epoch_manager.HasEpoch(message.epoch_number));

        // Notify the mempool that a new epoch has started, no matter if we are running a proposer
        // or not.
        mempool.OnEpochStarted(mempool_proposer_thread,
                               epoch_manager.GetEpoch(message.epoch_number));

        if (!epoch_manager.GetEpoch(message.epoch_number)
                 .IsInCommittee(our_private_keys.GetAddress())) {
          // We are not in this epoch, so should not create a data chain proposer.
          spdlog::info(
              "Not starting own data chain for epoch {} as this node is not in the committee.",
              message.epoch_number);
          return;
        }

        // Determine if this node has previously started a data chain for this epoch. If it has, we
        // cannot start another one, as the node will produce conflicting blocks.
        //
        // If this is the case, the node will need to wait for the next epoch to start a data chain.
        StorageKey storage_key =
            StorageKey::KeyFromInt(StorageKeyType::STARTED_DATA_CHAIN_EPOCH, message.epoch_number);
        if (storage_database.HasData(storage_key)) {
          spdlog::info(
              "Not starting own data chain for epoch {} due to this node having previously started "
              "this data chain.",
              message.epoch_number);
          return;
        }

        // This node has not started this epoch before. Mark that it now has.
        storage_database.SetSmashData(storage_key, true);

        // Create the data chain proposer for the next epoch.
        RELEASE_ASSERT(!data_chain_proposer);
        data_chain_proposer = std::make_unique<DataChainProposer>(
            chain_parameters, storage_database, protocol_outgoing_router,
            node_actor_manager.data_network.GetAsyncDataNetwork(),
            [this](AdvanceDataChainTransaction transaction) {
              this->node_actor_manager.consensus_actor.BlockingSend(
                  ConsensusSendTransaction{std::move(transaction)});
            },
            our_private_keys, our_private_keys.GetPublicKeys(), epoch_manager, message.epoch_number,
            mempool, mempool_proposer_thread, data_chain_compressor);
      });
}

}  // namespace somnia