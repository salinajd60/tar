#pragma once

#include "somnia/lib/optional.h"
#include "somnia/mempool/mempool_common.h"
#include "somnia/mempool/mempool_transaction_queue.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_batch.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::mempool {

inline GaugeMetric<std::uint64_t> kNumTransactionsInTransactionValidator{
    "mempool_transaction_validator_queue_size"};
inline ThreadSafeCounterMetric<std::uint64_t> kNumTransactionsValidated{
    "mempool_transaction_validator_num_validated"};

// The `MempoolTransactionValidator` is a pipeline which is able to asynchronously validate
// transactions using the backend's validation cores. It is a simple queue which places transactions
// onto a separate queue for each validation worker.
//
// If the transaction is not valid, the transaction's submission callback is responded to during
// validation, and the transaction is dropped. In other words, only valid transactions come out the
// other end.
//
// All transactions retain their order throughout the validation process.
//
struct MempoolTransactionValidator {
  MempoolTransactionValidator(const ChainParameters& chain_parameters,
                              const SharedWorldState& world_state,
                              MempoolCallbackProcessor& callback_processor)
  : chain_parameters{chain_parameters}
  , world_state{world_state}
  , callback_processor{callback_processor} {
    // Create the validator shards.
    for (std::size_t i = 0; i < chain_parameters.local_parameters.num_validation_workers; i++) {
      validator_shards.emplace_back();
    }
  }

  void AddTransaction(AnyThread, MempoolTransaction transaction) {
    // Add the transaction onto the validation queues, in a round-robin fasion.
    // `CollectValidTransaction` pops off the transactions in exactly this round-robin order so that
    // the ordering of transactions is retained.
    std::uint64_t validator_index = num_transactions_added++ % validator_shards.size();

    // Then queue this transaction onto the validator shard's input queue.
    validator_shards[validator_index].input_queue.enqueue(
        QueuedTransaction{std::move(transaction)});
  }

  std::uint64_t NumInFlightTransactions(AnyThread) const {
    std::uint64_t num_finished = num_transactions_finished.load();
    std::uint64_t num_added = num_transactions_added.load();
    RELEASE_ASSERT(num_added >= num_finished);
    return num_added - num_finished;
  }

  // This is called from the backend validator cores. This will return false if there was no work to
  // do.
  bool RunValidatorShard(ValidationThread, std::size_t validator_index) {
    RELEASE_ASSERT(validator_index < validator_shards.size());
    ValidatorShard& shard = validator_shards[validator_index];

    // Process any input transactions.
    QueuedTransaction queued_transaction;
    std::uint64_t num_transactions_validated = 0;
    for (std::size_t i = 0; i < chain_parameters.local_parameters.mempool_parameters
                                    .max_num_transactions_to_validate_per_shard_tick;
         i++) {
      if (!shard.input_queue.try_dequeue(queued_transaction)) {
        // There are no more transactions to validate.
        break;
      }

      // Validate the transaction.
      MempoolResult<void> result;
      if (queued_transaction.transaction.is_batched_transaction) {
        result = ValidateBatchedTransaction(queued_transaction.transaction);
      } else {
        result = ValidateNonBatchedTransaction(queued_transaction.transaction);
      }
      num_transactions_validated++;

      if (result) {
        // The transaction is valid. Add to the output queue.
        queued_transaction.is_valid = true;
        shard.output_queue.emplace(std::move(queued_transaction));
      } else {
        // The transaction is invalid. Fire the submission callback with a failure.
        callback_processor.RunSubmissionCallback(AnyThread{}, queued_transaction.transaction,
                                                 result.error());

        // And add the result to the output queue.
        queued_transaction.is_valid = false;
        shard.output_queue.emplace(std::move(queued_transaction));
      }
    }

    // The validator tick doesn't actually move transactions in or our of the validator, so its a
    // sensible place to update the queue size metric.
    if (validator_index == 0) {
      kNumTransactionsInTransactionValidator.Set(NumInFlightTransactions(AnyThread{}));
    }
    kNumTransactionsValidated.Increment(num_transactions_validated);
    return num_transactions_validated > 0;
  }

  void CollectValidTransaction(ExecutionThread, FunctionView<void(MempoolTransaction)> on_result) {
    // We need to retain the order of the dequeued transactions, and we know which validation
    // shard the next transaction is on (as we round robin onto the shards, so we can round robin
    // off the shards).
    QueuedTransaction queued_transaction;
    while (true) {
      ValidatorShard& shard = validator_shards[num_transactions_finished % validator_shards.size()];
      if (shard.output_queue.try_dequeue(queued_transaction)) {
        if (queued_transaction.is_valid) {
          // This was a valid transaction.
          on_result(std::move(queued_transaction.transaction));
        }

        num_transactions_finished++;
      } else {
        // The next shard does not have a transaction, so we wait in order to retain the order.
        break;
      }
    }
  }

  void LedgerBlockExecuted(ExecutionThread, LedgerBlockNumber ledger_block_number) {
    last_executed_ledger_block_number = ledger_block_number;
  }

private:
  struct QueuedTransaction {
    MempoolTransaction transaction;
    // This is filled in by the validation cores.
    bool is_valid = false;
  };

  struct ValidatorShard {
    moodycamel::ConcurrentQueue<QueuedTransaction> input_queue;
    moodycamel::ReaderWriterQueue<QueuedTransaction> output_queue;
  };

  ChainParameters chain_parameters;
  const SharedWorldState& world_state;
  MempoolCallbackProcessor& callback_processor;
  std::vector<ValidatorShard> validator_shards;
  std::atomic<std::uint64_t> num_transactions_added = 0;
  std::atomic<std::uint64_t> num_transactions_finished = 0;
  std::atomic<LedgerBlockNumber> last_executed_ledger_block_number = 0;

  MempoolResult<void> ValidateNonBatchedTransaction(MempoolTransaction& mempool_transaction) {
    // Load the current versioned parameters.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            last_executed_ledger_block_number);

    // Decode and validate the single transaction.
    TransactionView transaction;
    if (!TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
            chain_parameters, versioned_parameters, mempool_transaction.encoded_transaction_data,
            std::nullopt, transaction)) {
      // This transaction was invalid. Mark the transaction as invalid.
      return MempoolStatusCode::INVALID_TRANSACTION;
    }

    // The transaction is valid. Add in the decoded transaction.
    mempool_transaction.transaction.emplace(transaction.ToOwned());

    return ResultOk{};
  }

  MempoolResult<void> ValidateBatchedTransaction(MempoolTransaction& mempool_transaction) {
    // Try and decode the `BatchedTransactionData` from the transaction.
    BatchedTransactionData transaction_data;
    if (!smash::DeserialiseFromBuffer(mempool_transaction.encoded_transaction_data,
                                      transaction_data)) {
      // This is an invalid serialisation.
      return MempoolStatusCode::INVALID_TRANSACTION;
    }

    if (!world_state.GetAccountBLSLink(chain_parameters, last_executed_ledger_block_number,
                                       transaction_data.transaction.from)) {
      // We only allow linked accounts to send batched transactions.
      return MempoolStatusCode::ACCOUNT_NOT_LINKED;
    }

    if (transaction_data.transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      // We do not allow account link transactions in transaction batches.
      return MempoolStatusCode::INVALID_TRANSACTION;
    }

    // Load the current versioned parameters.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            last_executed_ledger_block_number);

    if (!transaction_data.transaction.TransactionIsValid(chain_parameters, versioned_parameters)) {
      // The transaction itself is invalid.
      return MempoolStatusCode::INVALID_TRANSACTION;
    }

    // Calculate the hash that the user is required to sign.
    Hash signed_hash =
        TransactionBatchView::GetTransactionHashUsedForSigning(transaction_data.transaction);
    if (ecdsa::RecoverAddressFromSignature(signed_hash, transaction_data.non_merkle_signature) !=
        Optional{transaction_data.transaction.from}) {
      // This is an invalid non merkle signature.
      return MempoolStatusCode::INVALID_SIGNATURE;
    }

    // The transaction is valid. Add in the decoded transaction.
    mempool_transaction.transaction.emplace(transaction_data.transaction.ToOwned());

    return ResultOk{};
  }
};

}  // namespace somnia::mempool