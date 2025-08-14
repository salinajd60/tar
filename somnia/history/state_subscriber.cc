#include "somnia/history/state_subscriber.h"

namespace somnia::history {

HistoryStateSubscriber::SubscriptionLock& HistoryStateSubscriber::GetSubscriptionLock() {
  return subscriptions_lock;
}

void HistoryStateSubscriber::ReaderThread_SetIsSubscribedToBlocks(SubscriptionLockGuard&,
                                                                  bool in_is_subscribed_to_blocks) {
  is_subscribed_to_blocks = in_is_subscribed_to_blocks;
}

void HistoryStateSubscriber::ReaderThread_SetIsSubscribedToAllTransactions(
    SubscriptionLockGuard&, bool in_is_subscribed_to_all_transactions) {
  is_subscribed_to_all_transactions = in_is_subscribed_to_all_transactions;
}

void HistoryStateSubscriber::ReaderThread_SetIsSubscribedToAllLogs(
    SubscriptionLockGuard&, bool in_is_subscribed_to_all_logs) {
  is_subscribed_to_all_logs = in_is_subscribed_to_all_logs;
}

void HistoryStateSubscriber::ReaderThread_SetIsSubscribedToTransactionsFromSender(
    SubscriptionLockGuard&, const Address& sender, bool is_subscribed) {
  if (is_subscribed) {
    subscribed_transaction_senders.emplace(sender);
  } else {
    subscribed_transaction_senders.erase(sender);
  }
}

void HistoryStateSubscriber::ReaderThread_SetIsSubscribedToLogsFromContract(SubscriptionLockGuard&,
                                                                            const Address& contract,
                                                                            bool is_subscribed) {
  if (is_subscribed) {
    subscribed_log_contracts.emplace(contract);
  } else {
    subscribed_log_contracts.erase(contract);
  }
}

Optional<LedgerBlockNumber>
HistoryStateSubscriber::ReaderThread_GetNextBlockToFinish(SubscriptionLockGuard&) const {
  return next_block_number;
}

void HistoryStateSubscriber::ReaderThread_ProcessFinishedResults(
    FunctionView<void(LedgerBlock, Span<const FinishedLog>, std::uint64_t)> on_finished_block,
    FunctionView<void(Span<const FinishedTransaction>)> on_finished_transactions) {
  // Drain the finished blocks.
  FinishedBlock finished_block;
  while (finished_blocks_queue.try_dequeue(finished_block)) {
    on_finished_block(finished_block.ledger_block, finished_block.matched_logs,
                      finished_block.num_transactions);
  }

  // Drain the finished transactions.
  FinishedTransactions finished_transactions;
  while (finished_transactions_queue.try_dequeue(finished_transactions)) {
    on_finished_transactions(finished_transactions.finished_transactions);
  }
}

void HistoryStateSubscriber::HistoryThread_BlockFinished(const LedgerBlock& ledger_block,
                                                         std::uint64_t num_transactions) {
  std::lock_guard guard{subscriptions_lock};
  if (is_subscribed_to_blocks || !pending_logs_in_current_block.empty()) {
    FinishedBlock finished_block;
    finished_block.ledger_block = ledger_block;
    finished_block.matched_logs = std::move(pending_logs_in_current_block);
    finished_block.num_transactions = num_transactions;
    pending_logs_in_current_block.clear();
    finished_blocks_queue.enqueue(std::move(finished_block));
  }

  // Set the next block number which we expect.
  next_block_number = ledger_block.consensus_block.block_number + 1;
}

void HistoryStateSubscriber::HistoryThread_TransactionBundleFinished(
    Span<const TransactionView> transactions, Span<const TransactionId> transaction_ids,
    Span<const TransactionReceipt> transaction_receipts,
    std::uint64_t first_transaction_index_in_block,
    std::uint64_t num_logs_in_current_block_at_start) {
  std::lock_guard guard{subscriptions_lock};
  DEBUG_ASSERT(transactions.size() == transaction_receipts.size());
  FinishedTransactions finished_transactions;
  std::size_t num_logs_in_transaction_so_far = 0;
  std::size_t num_paid_for_transactions_so_far = 0;
  for (std::size_t i = 0; i < transactions.size(); i++) {
    const auto& transaction = transactions[i];
    const auto& transaction_id = transaction_ids[i];
    const auto& transaction_receipt = transaction_receipts[i];

    if (UNLIKELY(is_subscribed_to_all_transactions ||
                 subscribed_transaction_senders.count(transaction.from))) {
      // The reader thread has subscribed to this sender. Add it to the finished transaction list.
      FinishedTransaction& finished_transaction =
          finished_transactions.finished_transactions.emplace_back();
      finished_transaction.transaction_id = transaction_id;
      finished_transaction.sender = transaction.from;
      finished_transaction.transaction_status = transaction_receipt.status;
      finished_transaction.transaction_nonce = transaction.nonce;
    }

    if (UNLIKELY(is_subscribed_to_all_logs || !subscribed_log_contracts.empty())) {
      for (std::size_t log_index = 0; log_index < transaction_receipt.logs.size(); log_index++) {
        const auto& log = transaction_receipt.logs[log_index];
        if (UNLIKELY(is_subscribed_to_all_logs || subscribed_log_contracts.count(log.address))) {
          // The reader thread has subscribed to logs from this contract. Add it to the pending logs
          // in this block.
          FinishedLog& finished_log = pending_logs_in_current_block.emplace_back();
          finished_log.log = log;
          finished_log.log_index_in_block =
              num_logs_in_current_block_at_start + num_logs_in_transaction_so_far + log_index;
          finished_log.transaction_id = transaction_id;
          finished_log.transaction_index_in_block =
              first_transaction_index_in_block + num_paid_for_transactions_so_far;
        }
      }
    }

    // Add the number of logs in this transaction.
    num_logs_in_transaction_so_far += transaction_receipt.logs.size();

    // And see if this transaction was paid for.
    if (transaction_receipt.TransactionShouldBeRecorded()) {
      num_paid_for_transactions_so_far++;
    }
  }

  if (!finished_transactions.finished_transactions.empty()) {
    // Send the finished transaction atoms back to the reader thread.
    finished_transactions_queue.emplace(std::move(finished_transactions));
  }
}

}  // namespace somnia::history