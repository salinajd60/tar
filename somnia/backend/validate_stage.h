#pragma once

#include "somnia/backend/backend_pipeline.h"
#include "somnia/backend/common.h"
#include "somnia/backend/execute_stage.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::backend {

struct ValidateStage {
  ValidateStage(const ChainParameters& chain_parameters, mempool::Mempool& mempool,
                TransactionDisruptor& transaction_disruptor, SharedWorldState world_state,
                BackendPipelineInterface& backend_pipeline_interface)
  : chain_parameters{chain_parameters}
  , mempool{mempool}
  , world_state{world_state}
  , backend_pipeline_interface{backend_pipeline_interface} {
    // Create the workers.
    for (std::size_t worker_index = 0;
         worker_index < chain_parameters.local_parameters.num_validation_workers; worker_index++) {
      Worker worker;
      worker.worker_index = worker_index;
      worker.consumer = transaction_disruptor.CreateConsumer(
          "validator_consumer_" + std::to_string(worker_index), false);
      workers.emplace_back(std::move(worker));
    }
  }

  ~ValidateStage() {
    Stop();
  }

  NON_COPYABLE_OR_MOVABLE(ValidateStage);

  template <typename Func>
  void ForEachWorkerConsumer(Func&& func) {
    for (const auto& worker : workers) {
      func(*worker.consumer);
    }
  }

  void Start() {
    // Start each worker.
    for (std::size_t worker_index = 0; worker_index < workers.size(); worker_index++) {
      workers[worker_index].background_thread = std::make_unique<BackgroundThread>(
          fmt::format("val_worker_{}", worker_index),
          [this, worker_index](const IsRunningFlag& running) {
            Worker& worker = workers[worker_index];
            while (running) {
              worker.consumer->BlockingDequeueObjects(
                  [&](auto& message) {
                    if (!running.load(std::memory_order_relaxed)) {
                      // Stop processing anything if the worker has been instructed to stop.
                      return;
                    }

                    Match(message, [&](auto& m) { ProcessInput(worker, m, running); });
                  },
                  std::nullopt, [&] { DisruptorYield(worker); });
            }
          });
    }
  }

  void Stop() {
    // Stop all workers by resetting their background threads
    for (auto& worker : workers) {
      worker.background_thread.reset();
    }
  }

private:
  struct Worker {
    std::size_t worker_index;
    Optional<TransactionDisruptor::Consumer&> consumer;
    std::unique_ptr<BackgroundThread> background_thread;
    std::uint64_t num_batches_processed = 0;
    LedgerBlockNumber current_block_number = 0;
    Optional<const VersionedProtocolParameters&> current_versioned_parameters;
  };

  ChainParameters chain_parameters;
  mempool::Mempool& mempool;
  std::vector<Worker> workers;
  SharedWorldState world_state;
  BackendPipelineInterface& backend_pipeline_interface;
  // This is a token which lets us call validation thread methods on the mempool.
  mempool::ValidationThread mempool_validation_thread;

  void ProcessInput(Worker& worker, DecodedDataChainBlock& decoded_block, const IsRunningFlag&) {
    // Bump the batches we have processed.
    worker.num_batches_processed++;

    if (worker.num_batches_processed % workers.size() != worker.worker_index) {
      // We are not processing this batch.
      return;
    }

    // We should process this batch. Iterate through the encoded transactions, and decode and
    // validate each one.
    smash::SmashDecoder transaction_decoder{decoded_block.encoded_transaction_bundles};
    ByteSpanConst encoded_transaction_bundle;
    std::uint64_t num_decoded_transactions = 0;
    while (transaction_decoder.TryRead(encoded_transaction_bundle)) {
      // Find the number of transactions in this transaction bundle.
      std::size_t num_transactions =
          TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle);

      // Then find the span of transactions for this transaction bundle.
      RELEASE_ASSERT(num_decoded_transactions + num_transactions <=
                     decoded_block.transactions.size());
      Span<TransactionView> transactions(&decoded_block.transactions[num_decoded_transactions],
                                         num_transactions);
      Span<TransactionId> transaction_ids(&decoded_block.transaction_ids[num_decoded_transactions],
                                          num_transactions);
      num_decoded_transactions += num_transactions;

      // Then find the transaction bundle type of this transaction bundle.
      TransactionBundleType transaction_bundle_type =
          TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle);

      if (transaction_bundle_type == TransactionBundleType::SINGLE_TRANSACTION) {
        // This bundle is a single Ethereum transaction. Decode and validate the transaction.
        RELEASE_ASSERT(num_transactions == 1);
        RELEASE_ASSERT(worker.current_versioned_parameters);
        bool result = TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
            chain_parameters, *worker.current_versioned_parameters, encoded_transaction_bundle,
            std::nullopt, transactions[0]);

        if (!result) {
          // This transaction was invalid, so the entire batch is invalid.
          decoded_block.validate_result = false;
          return;
        }

        // Calculate the transaction ID.
        transaction_ids[0] =
            TransactionBundleDecoder::GetSingleTransactionId(encoded_transaction_bundle);
      } else {
        // This bundle is a transaction batch. Decode and validate the batch.
        RELEASE_ASSERT(transaction_bundle_type == TransactionBundleType::TRANSACTION_BATCH);

        bool result = TransactionBundleDecoder::DecodeAndValidateTransactionBatch(
            chain_parameters, worker.current_block_number, world_state, encoded_transaction_bundle,
            transactions);

        if (!result) {
          // This transaction batch was invalid, so the entire batch is invalid.
          decoded_block.validate_result = false;
          return;
        }

        // Then fill in the transaction IDs. This must succeed for all transactions as the batch is
        // valid.
        for (std::size_t transaction_index = 0; transaction_index < transaction_ids.size();
             transaction_index++) {
          transaction_ids[transaction_index] =
              TransactionBundleDecoder::GetTransactionBatchTransactionId(
                  chain_parameters, encoded_transaction_bundle, transaction_index)
                  .value_checked();
        }
      }
    }
    RELEASE_ASSERT(num_decoded_transactions == decoded_block.transactions.size());

    // All of the transactions were valid, so the batch is valid.
    decoded_block.validate_result = true;
  }

  void ProcessInput(Worker& worker, LedgerBlockStarted& message, const IsRunningFlag& running) {
    // Update the worker's current block number.
    worker.current_block_number = message.consensus_block.block_number;

    // Load the versioned parameters for this block.
    worker.current_versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            message.consensus_block.block_number);

    if (chain_parameters.protocol_parameters.allow_transaction_batches) {
      // We cap the number of blocks that the validate stage can be ahead of the execute stage. This
      // is so we can guarantee BLS links are committed after a certain number of blocks. We only do
      // this if batching is enabled as it slows down the replays under a very high block rate.
      while (running.load(std::memory_order_relaxed) &&
             worker.current_block_number >=
                 backend_pipeline_interface.GetExecuteStageBlockNumber() +
                     chain_parameters.protocol_parameters.bls_link_usability_delay) {
        DisruptorYield(worker);
      }
    }
  }

  void ProcessInput(Worker& worker, LedgerBlockFinished& message, const IsRunningFlag&) {
    if (worker.worker_index == 0) {
      // Add the latency sample for the validation. This is only done by the first worker to avoid
      // race conditions.
      message.latency_metrics.time_finished_validating = RealClock::now();
    }
  }

  void ProcessInput(Worker&, EpochFinishedMessage&, const IsRunningFlag&) {
    // The validation stage doesn't need to respond to an epoch finishing.
  }

  void ProcessInput(Worker&, ShutdownPipeline&, const IsRunningFlag&) {
    // The validation stage does not need to respond to a shutdown.
  }

  void DisruptorYield(Worker& worker) {
    // Instead of just yielding when there is no validator work do to, run the mempool validation
    // shards instead. This validates transactions coming into the mempool.
    bool did_work = mempool.TickValidatorShard(mempool_validation_thread, worker.worker_index);

    if (!did_work) {
      // If we did no work, actually yield the thread. We do this by sleeping a short amount of time
      // because it takes work off our cores, and we are not very latency sensitive.
      std::this_thread::yield();
    }
  }
};

}  // namespace somnia::backend