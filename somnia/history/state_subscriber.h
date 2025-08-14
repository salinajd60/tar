#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/function_view.h"
#include "somnia/state/block.h"
#include "somnia/state/transaction.h"

namespace somnia::history {

// The `HistoryStateSubscriber` is a pub-sub system between the history core and the API cores. The
// APISubscriber sets up subscriptions via this class, which the history core then sends back data
// for.
struct HistoryStateSubscriber {
  struct FinishedTransaction {
    // This is transaction ID of the transaction which was executed.
    TransactionId transaction_id;

    // This is the sender of the transaction.
    Address sender;

    // This is the execution status of the transaction.
    TransactionStatus transaction_status;

    // This is the nonce of the finished transaction.
    std::uint64_t transaction_nonce;
  };

  struct FinishedLog {
    TransactionLog log;
    std::uint64_t log_index_in_block;
    TransactionId transaction_id;
    std::uint64_t transaction_index_in_block;
  };

  // Changing the subscriptions requires taking a lock on the subscription data. The caller can then
  // make multiple changes within the same critical section.
  using SubscriptionLock = FastLock;
  using SubscriptionLockGuard = std::lock_guard<SubscriptionLock>;

  SubscriptionLock& GetSubscriptionLock();
  void ReaderThread_SetIsSubscribedToBlocks(SubscriptionLockGuard&, bool is_subscribed_to_blocks);
  void ReaderThread_SetIsSubscribedToAllTransactions(SubscriptionLockGuard&,
                                                     bool is_subscribed_to_all_transactions);
  void ReaderThread_SetIsSubscribedToAllLogs(SubscriptionLockGuard&,
                                             bool is_subscribed_to_all_logs);
  void ReaderThread_SetIsSubscribedToTransactionsFromSender(SubscriptionLockGuard&,
                                                            const Address& sender,
                                                            bool is_subscribed);
  void ReaderThread_SetIsSubscribedToLogsFromContract(SubscriptionLockGuard&,
                                                      const Address& contract, bool is_subscribed);
  Optional<LedgerBlockNumber> ReaderThread_GetNextBlockToFinish(SubscriptionLockGuard&) const;
  void ReaderThread_ProcessFinishedResults(
      FunctionView<void(LedgerBlock, Span<const FinishedLog>, std::uint64_t)> on_finished_block,
      FunctionView<void(Span<const FinishedTransaction>)> on_finished_transactions);
  void HistoryThread_BlockFinished(const LedgerBlock& ledger_block, std::uint64_t num_transactions);
  void HistoryThread_TransactionBundleFinished(Span<const TransactionView> transactions,
                                               Span<const TransactionId> transaction_ids,
                                               Span<const TransactionReceipt> transaction_receipts,
                                               std::uint64_t first_transaction_index_in_block,
                                               std::uint64_t num_logs_in_current_block_at_start);

private:
  struct FinishedBlock {
    LedgerBlock ledger_block;
    std::vector<FinishedLog> matched_logs;
    std::uint64_t num_transactions;
  };

  struct FinishedTransactions {
    std::vector<FinishedTransaction> finished_transactions;
  };

  FastLock subscriptions_lock;
  Optional<LedgerBlockNumber> next_block_number;
  UnorderedSet<HashableAddress> subscribed_transaction_senders;
  UnorderedSet<HashableAddress> subscribed_log_contracts;
  moodycamel::ReaderWriterQueue<FinishedBlock> finished_blocks_queue;
  moodycamel::ReaderWriterQueue<FinishedTransactions> finished_transactions_queue;
  bool is_subscribed_to_blocks = false;
  bool is_subscribed_to_all_transactions = false;
  bool is_subscribed_to_all_logs = false;
  std::vector<FinishedLog> pending_logs_in_current_block;
};

}  // namespace somnia::history