#include "somnia/node/consensus_actor.h"
#include "node_actor_manager.h"
#include "somnia/contracts/node_committee.h"

namespace somnia {

ConsensusActor::ConsensusActor(NodeActorManager& node_actor_manager,
                               const ChainParameters& chain_parameters,
                               StorageDatabase& storage_database, const Address& our_address,
                               const crypto::PrivateKeys& our_private_keys,
                               EpochManager& epoch_manager)
: Actor("consensus",
        chain_parameters.local_parameters.actor_queue_parameters.max_in_consensus_input_queue)
, node_actor_manager{node_actor_manager}
, chain_parameters{chain_parameters}
, storage_database{storage_database}
, our_private_keys{our_private_keys}
, epoch_manager{epoch_manager}
, protocol_outgoing_router{our_address,
                           node_actor_manager.protocol_network.GetAsyncProtocolNetwork()} {
  SetTickInterval(std::chrono::milliseconds(1));
}

void ConsensusActor::Tick() {
  if (!consensus_manager) {
    // We have not started consensus yet.
    return;
  }

  RELEASE_ASSERT(consensus_manager);
  consensus_manager->Tick();

  // Flush the outgoing messages.
  protocol_outgoing_router.FlushMessages();

  auto now = MonotonicClock::now();
  if (last_tick_time && now - *last_tick_time > std::chrono::milliseconds(300)) {
    spdlog::info("Long consensus tick time: {} ms", DurationToUnixMillis(now - *last_tick_time));
  }
  last_tick_time = now;
}

void ConsensusActor::ProcessInput(ConsensusActorInput&& input) {
  Match(
      std::move(input),
      [&](ConsensusStartFromBlock&& message) {
        if (has_stopped_all_voting) {
          // We have been instructed to stop all voting, so don't make a new consensus manager.
          spdlog::info(
              "Not starting consensus due to having previously been instructed to stop all "
              "voting.");
          return;
        }

        // Stop the current consensus manager, if it exists.
        consensus_manager.reset();

        // And restart the backend pipeline, as we will now be sending the backend operations from
        // the new started block.
        node_actor_manager.backend_actor.BlockingSend(BackendStartFromBlock{message.ledger_block});

        // Then start the consensus manager with the new starting block.
        consensus_manager = std::make_unique<ConsensusManager>(
            chain_parameters, storage_database, protocol_outgoing_router, our_private_keys, *this,
            epoch_manager, message.ledger_block);
      },
      [&](ConsensusSendTransaction&& message) {
        RELEASE_ASSERT(consensus_manager);
        consensus_manager->SubmitTransaction(std::move(message.consensus_transaction));
      },
      [&](ConsensusManagerMessage&& message) {
        if (!consensus_manager) {
          // We have not started consensus yet. Drop the message.
          return;
        }

        Match(
            message, [&](const auto& m) { consensus_manager->ReceivedMessage(m); },
            [](const TaggedVariantUnknownValue&) {});
      },
      [&](ConsensusStopAllVoting&&) {
        spdlog::critical(
            "ConsensusActor has been instructed to stop all voting. Shutting down the consensus "
            "manager.");
        has_stopped_all_voting = true;
        consensus_manager.reset();
      });
}

void ConsensusActor::EpochStarted(EpochNumber epoch_number) {
  RELEASE_ASSERT(epoch_manager.HasEpoch(epoch_number));

  // Notify the relevent actors that this epoch has started.
  node_actor_manager.data_chain_proposer_actor.BlockingSend(EpochStartedMessage{epoch_number});
  node_actor_manager.peer_network_actor.BlockingSend(EpochStartedMessage{epoch_number});
}

void ConsensusActor::ConsensusBlockCommitted(const ConsensusBlock& consensus_block) {
  // Notify the data chain proposer that this block has been committed. This must be sent to the
  // proposer correctly ordered w.r.t. the EpochStartedMessage messages.
  node_actor_manager.data_chain_proposer_actor.BlockingSend(
      DataChainProposerConsensusBlockReachedConsensus{consensus_block});

  // And send this block to the backend for execution.
  node_actor_manager.backend_actor.BlockingSend(BackendRunConsensusBlock{consensus_block});

  if (consensus_block.delayed_ledger_block_hash != ZeroHash() &&
      chain_parameters.protocol_parameters.CanStartFromBlock(
          consensus_block.delayed_ledger_block_number)) {
    // This ConsensusBlock includes a commitment to a delayed ledger block which we can start from.
    // This means that this startable block number has reached consensus, and it is therefore safe
    // to restart this node from this block number.

    // Somnia operates as a pipeline. The nodes reach consensus on PBFT request batches (which
    // contain "advancements" to data chains), and the entire rest of the pipeline is local
    // deterministic logic that ends with a ledger block.
    //
    // But what if nodes locally execute blocks differently, say due to a non-determinism bug? They
    // will come to a different ledger block hash to their peers.
    //
    // In order to detect these execution divergences, Somnia requires all PBFT request batches to
    // include the ledger block hash from 16 (ledger_block_commit_delay) blocks ago. If enough nodes
    // locally disagree on block X, consensus will not be reached on block X + 16, and the chain
    // will stall.
    //
    // When this happens, Somnia needs to be able to release an update to fix the non-determinism
    // bug, ask node operators to update, and get a guarantee that the chain will then continue to
    // progress. To make progress, the nodes will need to start from a block which they know has
    // successfully reached consensus. If they started from their latest locally executed block,
    // they could be starting from the incorrect ledger block that they had calculated with the
    // previous (buggy) version of Somnia, and although the bug is fixed, they will still not be on
    // the same fork as the node pool, so the committee will not be able to make progress if this is
    // the case for over one third of the voting pool.
    //
    // Note that it is only the _execution_ that we are rolling back and replaying in this case. All
    // nodes retain the same consensus information as before in their storage database, so exactly
    // the same PBFT request batches will still get committed, we are just re-executing them locally
    // to come to the correct ledger block hash given the bug fix. In other words, this isn't
    // rewriting the "front" of the pipeline, containing the finalised transactions, it is rewriting
    // the "materialisation" of the execution of those transactions to be correct.
    storage_database.SetSmashData<std::pair<LedgerBlockNumber, Hash>>(
        StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK),
        {consensus_block.delayed_ledger_block_number, consensus_block.delayed_ledger_block_hash});
  }

  SOMETIMES(consensus_block.block_number > 0, "ConsensusActor::ConsensusBlockCommitted");
}

void ConsensusActor::EpochFinished(EpochNumber epoch_number) {
  // Send this message to the backend.
  node_actor_manager.backend_actor.BlockingSend(BackendEpochFinished{epoch_number});
}

void ConsensusActor::VotePeersAsInactive(const std::vector<Address>& peers) {
  // Submit a transaction to vote these peers as inactive.
  spdlog::info("Submitting votes for inactive peers: {}", peers);
  TransactionOwned transaction = NodeCommitteeContract::CreateVoteInactiveNodesTransaction(
      our_private_keys.GetAddress(), peers,
      chain_parameters.local_parameters.liveness_report_transaction_expiry);
  node_actor_manager.transaction_sender_actor.BlockingSend(
      TransactionSenderSendUnreliableTransaction{std::move(transaction)});
}

}  // namespace somnia