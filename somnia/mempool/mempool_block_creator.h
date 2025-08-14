#pragma once

#include "in_flight_transaction_tracker.h"
#include "mempool_callback_processor.h"
#include "mempool_transaction_validator.h"
#include "somnia/mempool/mempool_transaction_queue.h"
#include "somnia/state/transaction.h"

namespace somnia::mempool {

// This class is able to accept new transactions, validate them, and then build "blocks" of
// transactions out of the queued up transactions which it believes are currently executable. In
// order to achieve this, it owns a `MempoolTransactionValidator`, a `MempoolTransactionQueue` and
// an `InFlightTransactionTracker`, as well as a queue of currently executable transactions. It
// passes transactions along a pipeline consisting of these. Any transaction in the executable
// transaction queue (executable according to the `InFlightTransactionTracker`), will then make its
// way into a "block".
//
// The ValidatorMempool then operates two of these "block creator" pipelines, one for batched
// transactions, whose "blocks" turn into transaction batches, and one for non-batched transactions,
// whose "blocks" form the basis for the data chain blocks.
//
struct MempoolBlockCreator {
  MempoolBlockCreator(const std::string& block_creator_name,
                      const ChainParameters& chain_parameters, Address our_address,
                      MempoolCallbackProcessor& callback_processor,
                      MonotonicClock::duration block_creation_interval,
                      FrontendResources target_frontend_resources_per_block,
                      const SharedWorldState& world_state)
  : chain_parameters{chain_parameters}
  , our_address{our_address}
  , block_creator_name{block_creator_name}
  , callback_processor{callback_processor}
  , block_creation_interval{block_creation_interval}
  , target_frontend_resources_per_block{target_frontend_resources_per_block}
  , transaction_validator{chain_parameters, world_state, callback_processor}
  , non_executable_transaction_queue{block_creator_name,
                                     chain_parameters.local_parameters.mempool_parameters
                                         .max_num_transactions_in_non_executable_queue} {}

  void AddTransaction(AnyThread thread, MempoolTransaction transaction) {
    // When we add a transaction, we add it onto the transaction validator so it can get decoded
    // and validated before we do anything else with it.
    transaction_validator.AddTransaction(thread, std::move(transaction));
  }

  std::uint64_t NumQueuedTransactions(AnyThread thread) const {
    return transaction_validator.NumInFlightTransactions(thread) +
        executable_transaction_queue_size +
        non_executable_transaction_queue.NumTransactions(thread);
  }

  bool TickValidatorShard(ValidationThread thread, std::size_t validator_index) {
    // Run the validator shards for the transaction validator.
    return transaction_validator.RunValidatorShard(thread, validator_index);
  }

  bool TickExecutionCore(ExecutionThread thread, const WorldState& world_state, bool during_yield) {
    // Collect the valid transactions from the transaction validator, adding them to the transaction
    // queues if they are potentially executable given the in-flight transactions.
    bool did_any_work = false;
    transaction_validator.CollectValidTransaction(thread, [&](MempoolTransaction transaction) {
      did_any_work = true;

      // This transaction is valid. See if it is currently executable given our in-flight
      // transactions, in which case we place onto the executable queue.
      MempoolStatusCode transaction_status = in_flight_transaction_tracker.TryAddTransaction(
          thread, world_state, *transaction.transaction);
      InFlightTransactionTracker::ExecutionStatus execution_status =
          InFlightTransactionTracker::GetExecutionStatus(transaction_status);
      if (execution_status == InFlightTransactionTracker::ExecutionStatus::CAN_NEVER_BE_EXECUTED) {
        // This transaction will never be executable, so we should not add it to the mempool.
        // Respond with a failure and drop the transaction.
        callback_processor.RunSubmissionCallback(AnyThread{}, transaction, transaction_status);
        return;
      }

      if (execution_status == InFlightTransactionTracker::ExecutionStatus::CAN_BE_EXECUTED_NOW) {
        // This transaction is executable, and has been added to the tracker. Fire the callback and
        // then add to the executable queue.
        callback_processor.RunSubmissionCallback(AnyThread{}, transaction, ResultOk{});
        AddTransactionToExecutableQueue(std::move(transaction));
        return;
      }

      // Otherwise we keep the transaction, as it may be executable in the future. Fire the callback
      // and add it onto the non-executable transaction queue.
      DEBUG_ASSERT(execution_status ==
                   InFlightTransactionTracker::ExecutionStatus::COULD_BE_EXECUTED_IN_FUTURE);
      if (!non_executable_transaction_queue.TryPushTransaction(thread, transaction)) {
        // We could not add the transaction as the non executable queue is full. Fail and drop the
        // transaction.
        callback_processor.RunSubmissionCallback(AnyThread{}, transaction,
                                                 MempoolStatusCode::MEMPOOL_FULL);
      } else {
        // We could add to the queue. Fire the submission callback.
        callback_processor.RunSubmissionCallback(AnyThread{}, transaction, ResultOk{});
      }
    });

    // Then work our way through the non-executable transaction queue, seeing if any transactions
    // are now executable.
    std::size_t num_transactions_processed = 0;
    non_executable_transaction_queue.ProcessTransactions(
        thread,
        [&](MempoolTransaction& transaction) -> MempoolTransactionQueue::TransactionDecision {
          if (!during_yield) {
            // We only process non-executable transactions if we are in the execution yield,
            // otherwise we skip to prioritise the backend.
            return MempoolTransactionQueue::TransactionDecision::STOP;
          }

          if (num_transactions_processed++ >
              chain_parameters.local_parameters.mempool_parameters
                  .max_non_executable_transactions_to_process_per_tick) {
            // We only process a limited set of transactions each execution tick to prioritise the
            // backend execution.
            return MempoolTransactionQueue::TransactionDecision::STOP;
          }
          did_any_work = true;

          // See if this transaction is now executable given our in-flight  transactions, in which
          // case we place onto the executable queue.
          MempoolStatusCode transaction_status = in_flight_transaction_tracker.TryAddTransaction(
              thread, world_state, *transaction.transaction);
          InFlightTransactionTracker::ExecutionStatus execution_status =
              InFlightTransactionTracker::GetExecutionStatus(transaction_status);
          if (execution_status ==
              InFlightTransactionTracker::ExecutionStatus::CAN_NEVER_BE_EXECUTED) {
            // This transaction is now never be executable, drop the transaction.
            return MempoolTransactionQueue::TransactionDecision::POP_THIS_TRANSACTION;
          }

          if (execution_status ==
              InFlightTransactionTracker::ExecutionStatus::CAN_BE_EXECUTED_NOW) {
            // This transaction is currently executable, and has now been added to the in-flight
            // tracker. Move to the executable transaction queue.
            AddTransactionToExecutableQueue(std::move(transaction));
            return MempoolTransactionQueue::TransactionDecision::POP_THIS_TRANSACTION;
          }

          // Otherwise this transaction is still potentially executable in the future.  Move it to
          // the back of the queue, unless the queue is nearly full, in which case we drop the
          // transaction in favour of new transactions which are nearly executable.
          if (non_executable_transaction_queue.NumTransactions(AnyThread{}) >=
              chain_parameters.local_parameters.mempool_parameters
                  .target_num_transactions_in_non_executable_queue) {
            return MempoolTransactionQueue::TransactionDecision::POP_ANY_TRANSACTION_FROM_SENDER;
          } else {
            return MempoolTransactionQueue::TransactionDecision::ADD_TO_BACK_OF_QUEUE;
          }
        });

    // Then try and create a block.
    if (TryCreateBlock(thread)) {
      did_any_work = true;
    }

    // Update our queue metrics after processing a full tick.
    validation_queue_size.Set(transaction_validator.NumInFlightTransactions(AnyThread{}));
    executable_queue_size.Set(executable_transaction_queue.size());
    prioritised_executable_queue_size.Set(prioritised_executable_transaction_queue.size());
    non_executable_queue_size.Set(non_executable_transaction_queue.NumTransactions(AnyThread{}));
    executable_transaction_queue_size =
        executable_transaction_queue.size() + prioritised_executable_transaction_queue.size();
    return did_any_work;
  }

  // This must be called for all transactions included in any block that this creator created.
  void TransactionExecuted(ExecutionThread thread, const TransactionView& transaction,
                           const TransactionReceipt& receipt) {
    in_flight_transaction_tracker.TransactionExecuted(thread, transaction, receipt);
  }

  Optional<std::pair<std::vector<MempoolTransaction>, FrontendResources>>
  TryPopCreatedBlock(ProposerThread) {
    std::lock_guard guard{created_block_lock};
    Optional<CreatedBlock> block = std::move(created_block);
    created_block.reset();
    if (block) {
      return std::make_pair(std::move(block->transactions), block->frontend_resources);
    } else {
      return std::nullopt;
    }
  }

  void LedgerBlockExecuted(ExecutionThread thread, LedgerBlockNumber ledger_block_number) {
    transaction_validator.LedgerBlockExecuted(thread, ledger_block_number);
  }

private:
  struct CreatedBlock {
    std::vector<MempoolTransaction> transactions;
    FrontendResources frontend_resources;
  };

  ChainParameters chain_parameters;
  Address our_address;
  std::string block_creator_name;
  MempoolCallbackProcessor& callback_processor;
  MonotonicClock::duration block_creation_interval;
  FrontendResources target_frontend_resources_per_block;
  MempoolTransactionValidator transaction_validator;
  // Transactions enter this tracker when they get placed onto `executable_transaction_queue`.
  InFlightTransactionTracker in_flight_transaction_tracker{chain_parameters};
  std::deque<MempoolTransaction> executable_transaction_queue;
  // We keep a separate transaction queue for transactions sent from this node address. These are
  // always placed into proposed data chain blocks first, allowing this node to prioritise its own
  // protocol transactions even when Somnia is being rate limited (as we always allow a small amount
  // of gas from the beginning of each data chain block even under high load).
  std::deque<MempoolTransaction> prioritised_executable_transaction_queue;
  std::atomic<std::uint64_t> executable_transaction_queue_size = 0;
  MempoolTransactionQueue non_executable_transaction_queue;
  FastLock created_block_lock;
  Optional<CreatedBlock> created_block;
  MonotonicClock::time_point last_block_creation_time = MonotonicClock::now();
  // This is set to true if the previous block had to stop due to hitting the limits (instead of
  // running out of executable transactions). If this is the case, we build the next block as soon
  // as the consumer pops a block, to allow the consumer to control the rate if we are saturated.
  bool last_block_was_full = false;
  GaugeMetric<std::uint64_t> validation_queue_size{"mempool_validation_queue_size",
                                                   {{"name", block_creator_name}}};
  GaugeMetric<std::uint64_t> executable_queue_size{"mempool_executable_queue_size",
                                                   {{"name", block_creator_name}}};
  GaugeMetric<std::uint64_t> prioritised_executable_queue_size{
      "mempool_prioritised_executable_queue_size", {{"name", block_creator_name}}};
  GaugeMetric<std::uint64_t> non_executable_queue_size{"mempool_non_executable_queue_size",
                                                       {{"name", block_creator_name}}};

  bool TryCreateBlock(ExecutionThread) {
    if (!last_block_was_full &&
        MonotonicClock::now() < last_block_creation_time + block_creation_interval) {
      // The previous block was not full, and not enough time has elapsed since we last made a
      // block. Wait.
      return false;
    }

    {
      std::lock_guard guard{created_block_lock};
      if (created_block) {
        // There is already a block waiting to be popped.
        return false;
      }
    }

    // Try and create a new block from as many currently executable transactions as we can.
    CreatedBlock result;
    last_block_was_full = false;
    auto drain_transaction_queue = [&](std::deque<MempoolTransaction>& transaction_queue) {
      while (!transaction_queue.empty()) {
        MempoolTransaction& transaction = transaction_queue.front();

        // Calculate the resources required for this transaction.
        FrontendResources transaction_resources{
            transaction.transaction->GetValidationGasFeeIfECDSASigned(chain_parameters), 0,
            smash::SmashEncoder::GetEncodedSizeForBasicType(transaction.encoded_transaction_data)};

        // See if we have enough space in the block for this transaction.
        if (!(result.frontend_resources + transaction_resources)
                 .FitsInLimit(target_frontend_resources_per_block)) {
          if (result.transactions.empty()) {
            // This is the first transaction in the block. We always add this transaction even if it
            // is over the target.
          } else {
            // This takes us over the target limit, and we are already including transactions. Stop
            // without consuming this transaction.
            last_block_was_full = true;
            break;
          }
        }

        // There is space for this transaction. Add it.
        result.transactions.emplace_back(std::move(transaction));
        result.frontend_resources += transaction_resources;
        transaction_queue.pop_front();
      }
    };

    // Process the prioritised execution queue first.
    drain_transaction_queue(prioritised_executable_transaction_queue);
    drain_transaction_queue(executable_transaction_queue);

    // Update the last created block time.
    last_block_creation_time = MonotonicClock::now();

    // And set the block.
    std::lock_guard guard{created_block_lock};
    created_block = std::move(result);
    return true;
  }

  // This can only be called for MempoolTransactions which have already been validated and decoded.
  void AddTransactionToExecutableQueue(MempoolTransaction transaction) {
    // We prioritise all transactions from this validator.
    RELEASE_ASSERT(transaction.transaction);
    if (transaction.transaction->from == our_address) {
      prioritised_executable_transaction_queue.emplace_back(std::move(transaction));
    } else {
      executable_transaction_queue.emplace_back(std::move(transaction));
    }
  }
};

}  // namespace somnia::mempool