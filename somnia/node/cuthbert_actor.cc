#include "somnia/node/cuthbert_actor.h"

#include "node_actor_manager.h"

namespace somnia {

inline GaugeMetric<std::uint64_t> kCuthbertLastExecutedBlock{"cuthbert_last_executed_block"};
inline GaugeMetric<std::uint64_t> kCuthbertDetectedDivergence{"cuthbert_detected_divergence"};

CuthbertActor::CuthbertActor(NodeActorManager& node_actor_manager,
                             const ChainParameters& chain_parameters,
                             StorageDatabase& in_storage_database,
                             const SharedWorldState& shared_world_state)
: Actor("cuthbert", 1024)
, node_actor_manager{node_actor_manager}
, chain_parameters{chain_parameters}
, storage_database{in_storage_database} {
  if (chain_parameters.local_parameters.cuthbert_parameters.enabled) {
    // Create the Cuthbert instance.
    spdlog::info("Enabling Cuthbert");
    if (!chain_parameters.local_parameters.enable_tracing_support) {
      spdlog::fatal("Cuthbert requires tracing support to be enabled.");
    }

    cuthbert.emplace(chain_parameters, storage_database, shared_world_state, true);
    SetTickInterval(std::chrono::milliseconds(100));

    // And start a timer to print the latest status.
    event_loop.SetRepeatedTimer(std::chrono::seconds(5), [this] {
      if (!last_processed_block_number) {
        // Cuthbert has not started processing blocks yet.
        return;
      }

      // Load the latest executed block.
      LedgerBlockNumber latest_block_number =
          storage_database
              .GetSmashData<LedgerBlockNumber>(
                  StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER))
              .value_or(0);

      // And compare this to the latest Cuthbert processed block.
      RELEASE_ASSERT(latest_block_number >= *last_processed_block_number);
      spdlog::info(
          "Cuthbert has processed up to block {} (vs latest executed {}). He is {} blocks behind.",
          *last_processed_block_number, latest_block_number,
          latest_block_number - *last_processed_block_number);
    });
  }
}

void CuthbertActor::Tick() {
  RELEASE_ASSERT(cuthbert);

  if (!last_processed_block_number) {
    // Execution has not started yet.
    return;
  }

  // Find the latest executed block.
  Optional<LedgerBlockNumber> latest_block_number =
      storage_database.GetSmashData<LedgerBlockNumber>(
          StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER));
  if (!latest_block_number) {
    // No block number has been written to the storage database yet.
    return;
  }

  // This should never be less than our last processed block number, as execution can never go
  // backwards within a single node instance.
  RELEASE_ASSERT(*latest_block_number >= *last_processed_block_number);

  // Execute the new blocks with Cuthbert, up to a maximum number per tick, in order to not starve
  // the tick.
  for (std::size_t i = 0; *latest_block_number > *last_processed_block_number &&
       i < chain_parameters.local_parameters.cuthbert_parameters.max_blocks_per_tick;
       i++) {
    if (!GetIsRunningFlag()) {
      // The actor has been shut down. Stop.
      break;
    }

    // See if Cuthbert supports the next block number.
    LedgerBlockNumber block_number = *last_processed_block_number + 1;
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(block_number);
    if (!versioned_parameters.cuthbert_is_supported) {
      // Cuthbert does not support this part of history. Skip the block (but intentionally do not
      // update the last executed metric, as we have not started executing anything yet).
      last_processed_block_number = block_number;
      continue;
    }

    // Try and load the next block hash.
    Optional<Hash> block_hash = storage_database.GetSmashData<Hash>(
        StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, block_number));
    if (!block_hash) {
      // The block hash for this block number has not been written yet.
      return;
    }

    // Then try and load the historical block.
    Optional<history::HistoricalLedgerBlock> block =
        storage_database.GetSmashData<history::HistoricalLedgerBlock>(
            StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS, *block_hash));
    if (!block) {
      // The historical block data has not been written yet.
      return;
    }

    // And execute this block with Cuthbert.
    if (!ExecuteBlock(*block)) {
      // Cuthbert has detected a divergence.
      spdlog::critical("Cuthbert detected a divergence on block {}.", block_number);
      kCuthbertDetectedDivergence.Set(1);

      if (chain_parameters.local_parameters.cuthbert_parameters.fatally_exit_on_divergence) {
        spdlog::fatal("Cuthbert configured to fatally shut down due to divergence on block {}",
                      block_number);
      }

      // See if we should stop all execution and consensus voting.
      if (chain_parameters.local_parameters.cuthbert_parameters.stop_executing_on_divergence) {
        spdlog::critical(
            "Cuthbert configured to hang all execution and voting due to divergence on block {}.",
            block_number);
        node_actor_manager.backend_actor.BlockingSend(BackendHangAllExecution{});
        node_actor_manager.consensus_actor.BlockingSend(ConsensusStopAllVoting{});
      }

      // Then hang this actor, as we have now detected a divergence.
      while (true) {
        spdlog::critical("Cuthbert detected divergence on block {}. Printing an error repeatedly.",
                         block_number);
        std::this_thread::sleep_for(std::chrono::seconds(5));
      }
    }

    last_processed_block_number = block_number;
    kCuthbertLastExecutedBlock.Set(block_number);
  }
}

void CuthbertActor::ProcessInput(CuthbertActorInput&& input) {
  Match(std::move(input), [&](const CuthbertExecutionStarted& message) {
    spdlog::info("Cuthbert starting to execute from block {}", message.starting_block_number);
    last_processed_block_number = message.starting_block_number;
  });
}

bool CuthbertActor::ExecuteBlock(const history::HistoricalLedgerBlock& block) {
  // Start the block in Cuthbert.
  if (!cuthbert->StartExecutingBlock(block.ledger_block)) {
    // This block could not be loaded yet, as the previous block hashes are not in the storage
    // database. In this case we still return true as no divergence has been detected, and future
    // blocks will eventually succeed now we are executing from this block number.
    spdlog::info(
        "Cuthbert skipping block number {} as the previous block hashes could not be loaded.",
        block.ledger_block.consensus_block.block_number);
    return true;
  }

  // Execute each non-privileged transaction in the block.
  bool any_transaction_failed = false;
  block.ForEachTransaction(
      chain_parameters,
      [&](const history::HistoricalTransactionBundle&, const TransactionId& transaction_id,
          const TransactionView& transaction,
          const history::HistoricalTransactionReceipt& transaction_receipt) {
        if (any_transaction_failed) {
          // A transaction has already failed, so don't execute any more.
          return;
        }

        // Cuthbert requires recordings to be collected, and this is a fatal error if it is missing,
        // as skipping this transaction will cause a divergent world state.
        if (!transaction_receipt.recording) {
          spdlog::error("Cuthbert missing recording for transaction {}. This is fatal.",
                        transaction_id);
          any_transaction_failed = true;
          return;
        }

        if (!cuthbert->ExecuteTransaction(
                transaction_id, transaction, transaction_receipt.transaction_receipt,
                transaction_receipt.recording->GetAssumingValid(), false)) {
          spdlog::error("Cuthbert failed to execute transaction {} on block {}.", transaction_id,
                        block.ledger_block.consensus_block.block_number);
          any_transaction_failed = true;
          return;
        }
      });
  if (any_transaction_failed) {
    return false;
  }

  // Then execute each of the privileged transactions in the block. We must do this to make sure the
  // Cuthbert database state is consistent with Somnia's.
  for (const history::PrivilegedTransactionReceipt& privileged_receipt :
       block.privileged_transactions) {
    if (!cuthbert->ExecuteTransaction(ZeroHash(), privileged_receipt.transaction,
                                      privileged_receipt.transaction_receipt,
                                      privileged_receipt.recording, true)) {
      spdlog::error("Cuthbert failed to execute privileged transaction {} on block {}.",
                    privileged_receipt.transaction,
                    block.ledger_block.consensus_block.block_number);
      return false;
    }
  }

  return true;
}

}  // namespace somnia