#pragma once

#include "mempool_common.h"
#include "somnia/state/transaction.h"

namespace somnia::mempool {

// The `MempoolTransactionQueue` holds all of the validated transactions which are sat in the
// mempool. It is "globally" a FIFO queue, but the transactions from each sender are automatically
// sorted by nonce within that queue.
//
// For example, if:
// * Sender A pushed nonce 5
// * Sender B pushed nonce 12
// * Sender A pushed nonce 3
// * Sender B pushed nonce 20
//
// The transactions would be popped off in order: (A, 3), (B, 12), (A, 5), (B, 20).
//
// This is important as it is fair across senders, but a single sender is able to take the place in
// line for only their own transactions, and we want to pop the transactions off in nonce order,
// which is only scoped to unique senders anyway.
//
// This is implemented by keeping a queue of senders only, alongside a mapping of the set of
// transactions from each sender. So in the above example, after the transactions are pushed, the
// queues state would be a queue of [A, B, A, B], and then a mapping for sender A with [3, 5] and a
// mapping for sender B with [12, 20].
//
// Further, the caller is able to "process" transactions at the front of the queue, and decide
// whether to pop the transaction, leave the transaction and stop processing the queue, or send the
// transaction back to the back of the queue. This is used by the `MempoolBlockCreator` and the
// `NonValidatorMempool` to send transactions that are not currently executable, but may be in the
// future (e.g. the transaction nonce is > account nonce), to the back of the queue, to be
// considered later.
//
struct MempoolTransactionQueue {
  MempoolTransactionQueue(const std::string& queue_name, std::uint64_t maximum_queue_size)
  : maximum_queue_size{maximum_queue_size}
  , transactions_in_queue_metric{"mempool_transactions_in_queue", {{"name", queue_name}}}
  , transactions_sent_to_back_of_queue_metric{"mempool_sent_to_back_of_queue",
                                              {{"name", queue_name}}} {}

  bool TryPushTransaction(ExecutionThread, MempoolTransaction transaction) {
    // Get or create this account state.
    SenderAccountState& sender_account = sender_accounts[transaction.transaction->from];

    if (sender_account.in_flight_transactions.contains(transaction.transaction->nonce)) {
      // This transaction's nonce is already in the mempool. If this is the case, we replace the
      // transaction and leave the senders place in the queue.
      sender_account.in_flight_transactions.at(transaction.transaction->nonce) =
          std::move(transaction);
      return true;
    }

    if (transaction_queue.size() >= maximum_queue_size) {
      // We are at the queue size limit. In this case we allow the sender to replace one of their
      // transactions with a lower transaction, if they are able to. Otherwise we fail the push.
      if (!sender_account.in_flight_transactions.empty() &&
          transaction.transaction->nonce < sender_account.in_flight_transactions.rbegin()->first) {
        // Replace the highest nonce transaction with this transaction.
        sender_account.in_flight_transactions.erase(
            sender_account.in_flight_transactions.rbegin()->first);
        sender_account.in_flight_transactions.emplace(transaction.transaction->nonce,
                                                      std::move(transaction));

        // And leave the senders place in the queue.
        return true;
      } else {
        // There is no transaction we can replace, and the queue is full.
        return false;
      }
    }

    // Add a slot for this sender in the transaction queue.
    transaction_queue.emplace_back(transaction.transaction->from);
    transactions_in_queue_metric.Set(transaction_queue.size());

    // Then add this transaction.
    sender_account.in_flight_transactions.emplace(transaction.transaction->nonce,
                                                  std::move(transaction));
    return true;
  }

  // A caller can process the transactions in this queue, and make decisions on what to do with each
  // transaction.
  enum class TransactionDecision {
    // The transaction will be removed from the queue and the next transaction will be processed.
    POP_THIS_TRANSACTION,

    // The caller can choose to drop the sender's position in the queue (at the front), and remove
    // the transaction with the largest nonce from the sender (i.e. drop the least likely
    // transaction to become executable). This will remove one transaction from the queue, so can be
    // used when the mempool is at capacity.
    POP_ANY_TRANSACTION_FROM_SENDER,

    // The transaction will be moved to the back of the queue and the next transaction will be
    // processed.
    ADD_TO_BACK_OF_QUEUE,

    // The transaction will be kept in the queue and the processing will stop.
    STOP
  };

  // The callback is able to consume ownership of the transaction if the decision is `REMOVE`
  void ProcessTransactions(
      ExecutionThread,
      FunctionView<TransactionDecision(MempoolTransaction& transaction)> process_transaction) {
    std::uint64_t num_transactions = transaction_queue.size();
    for (std::size_t i = 0; i < num_transactions; i++) {
      // Get the next sender who can send a transaction.
      Address sender = transaction_queue.front();

      // Lookup the sender account state, which must exist.
      SenderAccountState& sender_account = sender_accounts.at(sender);

      // This must have at least one transaction.
      RELEASE_ASSERT(!sender_account.in_flight_transactions.empty());

      // Ask the caller to process the transaction with the lowest nonce.
      TransactionDecision decision =
          process_transaction(sender_account.in_flight_transactions.begin()->second);

      if (decision == TransactionDecision::STOP) {
        // The caller wants to stop without consuming this transaction.
        break;
      }

      if (decision == TransactionDecision::ADD_TO_BACK_OF_QUEUE) {
        // The caller wants to keep this transaction but place it on the back of the queue. We only
        // need to send the sender to the back of the queue, and we can leave the transaction in the
        // SenderAccountState.
        transaction_queue.emplace_back(sender);
        transaction_queue.pop_front();
        transactions_sent_to_back_of_queue_metric.Increment();
        continue;
      }

      // The caller has asked to either pop this transaction, or any transaction from the sender.
      if (sender_account.in_flight_transactions.size() == 1) {
        // There is only one transaction left, so just delete the sender account.
        sender_accounts.erase(sender);
      } else if (decision == TransactionDecision::POP_THIS_TRANSACTION) {
        // The caller has asked to pop this transaction, which is the transaction with the lowest
        // nonce.
        sender_account.in_flight_transactions.erase(sender_account.in_flight_transactions.begin());
      } else {
        DEBUG_ASSERT(decision == TransactionDecision::POP_ANY_TRANSACTION_FROM_SENDER);
        // The caller has asked to pop any transaction from this sender (as well as the sender's
        // place in the queue). We want to pop the least likely transaction to get executed, which
        // is the transaction with the highest nonce from this sender.
        sender_account.in_flight_transactions.erase(
            sender_account.in_flight_transactions.rbegin()->first);
      }

      // And pop the sender off the list of transactions.
      transaction_queue.pop_front();
    }
    transaction_queue_size = transaction_queue.size();
    transactions_in_queue_metric.Set(transaction_queue.size());
  }

  std::size_t NumTransactions(AnyThread) const {
    return transaction_queue_size;
  }

private:
  struct SenderAccountState {
    // This is a map from transaction nonce to the transactions from this sender.
    OrderedMap<std::uint64_t, MempoolTransaction> in_flight_transactions;
  };

  // This is the list of the senders of each transaction in the queue. We process transactions in a
  // FIFO order, but having this indirection into `SenderAccountState` lets us always send the
  // transaction with the lowest nonce from that sender, so it allows out-of-order submissions from
  // the same sender, while still being fair across senders.
  std::deque<Address> transaction_queue;
  std::atomic<std::uint64_t> transaction_queue_size = 0;
  UnorderedMap<HashableAddress, SenderAccountState> sender_accounts;
  std::uint64_t maximum_queue_size;
  GaugeMetric<std::uint64_t> transactions_in_queue_metric{"mempool_transactions_in_queue"};
  ThreadUnsafeCounterMetric<std::uint64_t> transactions_sent_to_back_of_queue_metric{
      "mempool_sent_to_back_of_queue"};
};

}  // namespace somnia::mempool