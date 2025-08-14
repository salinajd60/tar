#pragma once

#include "in_flight_transaction_tracker.h"
#include "mempool_callback_processor.h"
#include "mempool_transaction_validator.h"
#include "somnia/state/transaction.h"

namespace somnia::mempool {

// In Somnia, only validators can run data chains, and data chains are the only way to submit
// transactions. This means that if a non-validator receives a transaction via the API, it needs to
// send that transaction to some validator for submission via a data chain.
//
// The problem is, this node does not know which validators are live or byzantine, and so it can't
// just send each transaction to one validator. We could instead broadcast the transaction to every
// validator (or just `f + 1` validators), which would guarantee submission under the `f` rule. The
// problem there, is we would then get a lot of duplicate transactions across multiple data chains.
// While not a hard liveness concern, that would sacrifice the potential throughput of the chain.
//
// Non-validators therefore do the following:
//
// 1. Received transactions are validated, and the node locally checks the sender account, based on
//    the latest execution state, to determine if the transaction is or will ever be executable.
//
// 2. If the transaction is valid and potentially executable, the node will send the transaction to
//    a single connected validator, sharded by the sender address.
//
// 3. The node then waits for a set number of executed ledger blocks, and looks to see if the
//    transaction is still executable. If it is still executable, the validator that was sent the
//    transaction must have failed to include it (as any executable transaction being executed makes
//    it never executable due to account nonces).
//
// 4. If the node determines the transaction is still executable after this delay, it sends it to a
//    different connected validator, and restarts the check timer. If the node determines the
//    transaction is not yet executable, then it cannot assume the validator must have sent it, so
//    it restarts the check timer without sending to another validator.
//
// 5. If after the retries, the node has sent the transaction to `f + 1` validators, then it drops
//    the transaction, as this means at least one non-Byzantine node did not submit the transaction.
//
// This class maintains a queue of "pending transactions", which are transactions it has sent to a
// validator but have not yet been executed. The execution core works its way through this queue,
// checking to see if each transaction is currently executable, and if enough time has elapsed to
// retry sending it to a different validator.
//
// Non-validator nodes are also not able to run their own transaction batching, as it would
// ultimately need to send the built batches to a validator node, and the validator would not know
// if the batch was filled with "sensible" transactions - meaning transactions which the node will
// have reasonably thought would be executable at the time of building the batch. The validator
// could use heuristics, for example allowing the batch if it believes > 50% of the transactions are
// executable, but at the moment we instead just make each validator run the batching process, and
// have non-validators forward transactions just like non-batched. This process is a bit more
// complicated, however, as the validator needs to route the requests for merkle signatures back
// through the non-validator node. This class also handles this routing.
//
struct NonValidatorMempool {
  NonValidatorMempool(const ChainParameters& chain_parameters, const Address& our_address,
                      PeerNetworkTransportInterface& peer_network_transport,
                      const SharedWorldState& world_state,
                      MempoolCallbackProcessor& callback_processor)
  : chain_parameters{chain_parameters}
  , protocol_outgoing_router{our_address, peer_network_transport}
  , transaction_validator{chain_parameters, world_state, callback_processor}
  , callback_processor{callback_processor} {}

  void AddTransaction(AnyThread thread, MempoolTransaction transaction) {
    if (NumQueuedTransactions(thread) >
        chain_parameters.local_parameters.mempool_parameters.max_num_transactions_in_mempool) {
      // There are too many transactions in the mempool. Drop this transaction.
      callback_processor.RunSubmissionCallback(AnyThread{}, transaction,
                                               MempoolStatusCode::MEMPOOL_FULL);
      return;
    }

    if (transaction.is_batched_transaction &&
        !chain_parameters.protocol_parameters.allow_transaction_batches) {
      // Transaction batches are not supported, so this node should never allow batched
      // transactions.
      callback_processor.RunSubmissionCallback(thread, transaction,
                                               MempoolStatusCode::INVALID_TRANSACTION);
      return;
    }

    transaction_validator.AddTransaction(thread, std::move(transaction));
  }

  void SubmitMerkleRoot(AnyThread, SignMerkleRootResponse response) {
    // We have received a merkle root signature as a non validator. Forward this to the node who is
    // building this batch.
    std::lock_guard guard{lock};
    protocol_outgoing_router.SendMessageToPeer<MempoolMessage>(
        response.builder_address, ForwardSignMerkleRootResponseMessage{std::move(response)});
  }

  std::uint64_t NumQueuedTransactions(AnyThread thread) const {
    return transaction_validator.NumInFlightTransactions(thread) + pending_transactions_size;
  }

  bool TickValidatorShard(ValidationThread thread, std::size_t validator_index) {
    return transaction_validator.RunValidatorShard(thread, validator_index);
  }

  void TickProposerThread(ProposerThread) {
    // Flush the current messages for each validator.
    std::lock_guard guard{lock};
    protocol_outgoing_router.FlushMessages();
  }

  bool TickExecutionCore(ExecutionThread thread, const WorldState& world_state) {
    // Acquire the lock over the shared state. This is a fair mutex and the other methods on this
    // class are small, so we should not be blocked for long on this.
    std::lock_guard guard{lock};

    if (!current_epoch) {
      // No epoch has started yet.
      return false;
    }

    // Collect the valid transactions and add them to our pending transactions.
    bool did_any_work = false;
    transaction_validator.CollectValidTransaction(thread, [&](MempoolTransaction transaction) {
      did_any_work = true;

      // This transaction is valid. See if it can ever be executable given the current
      // execution state.
      MempoolStatusCode transaction_status = transaction_tracker.SimulateAddingTransaction(
          thread, world_state, *transaction.transaction);
      InFlightTransactionTracker::ExecutionStatus execution_status =
          InFlightTransactionTracker::GetExecutionStatus(transaction_status);
      if (execution_status == InFlightTransactionTracker::ExecutionStatus::CAN_NEVER_BE_EXECUTED) {
        // This transaction will never be executable, so we should not add it to the mempool.
        // Respond with an error and drop the transaction.
        callback_processor.RunSubmissionCallback(AnyThread{}, transaction, transaction_status);
        return;
      }

      // This was a valid transaction. Respond to the submission.
      callback_processor.RunSubmissionCallback(AnyThread{}, transaction, ResultOk{});

      // And add it as a pending transaction and send to the first validator.
      PendingTransaction pending_transaction;
      pending_transaction.transaction = std::move(transaction);
      pending_transaction.non_validator_transaction_id = next_non_validator_transaction_id++;
      pending_transaction.voting_share_attempted = 0;
      pending_transaction.next_validator_index = GetFirstValidatorIndexForTransaction(transaction);

      // Then try and send this transaction to the next connected validator.
      if (!TrySubmitTransactionToNextValidator(pending_transaction)) {
        // There were no validators we could send this transaction to. Drop the transaction.
        return;
      }

      // Otherwise we could send the transaction to a validator. Enqueue the pending transaction
      // so that we can make sure it got executed (or retry if not).
      pending_transaction_retry_queue.emplace_back(
          pending_transaction.non_validator_transaction_id);
      pending_transactions.emplace(pending_transaction.non_validator_transaction_id,
                                   std::move(pending_transaction));
    });

    // Process any pending transactions that have been queued for enough blocks, and see if they are
    // still executable. If so, resend to a different validator at random.
    for (std::size_t i = 0; i < chain_parameters.local_parameters.mempool_parameters
                                    .max_processed_per_tick_in_non_validator_retry_queue;
         i++) {
      if (pending_transaction_retry_queue.empty()) {
        // We have nothing else to retry.
        break;
      }

      MempoolNonValidatorTransactionId non_validator_transaction_id =
          pending_transaction_retry_queue.front();
      PendingTransaction& next_transaction = pending_transactions.at(non_validator_transaction_id);
      if (current_block_number < next_transaction.next_retry_block_number) {
        // Not enough blocks have elapsed before we should retry this next transaction.
        break;
      }

      // Enough blocks have elapsed such that the validator we last sent this transaction to should
      // have been able to submit it onto their data chain. See if this transaction is no longer
      // executable (in which case we should not retry it).
      //
      // Get the execution status of this transaction.
      did_any_work = true;
      MempoolStatusCode transaction_status = transaction_tracker.SimulateAddingTransaction(
          thread, world_state, *next_transaction.transaction.transaction);
      InFlightTransactionTracker::ExecutionStatus execution_status =
          InFlightTransactionTracker::GetExecutionStatus(transaction_status);
      if (execution_status == InFlightTransactionTracker::ExecutionStatus::CAN_NEVER_BE_EXECUTED) {
        // We should no longer retry this transaction as it will never be executable. Drop the
        // transaction.
        pending_transactions.erase(non_validator_transaction_id);
        pending_transaction_retry_queue.pop_front();
        continue;
      }

      if (execution_status ==
          InFlightTransactionTracker::ExecutionStatus::COULD_BE_EXECUTED_IN_FUTURE) {
        // This transaction is not currently executable, but may be in the future. Add it to the
        // back of the pending transactions queue to get retried later, unless we are over the
        // target queue limit, in which case we drop the transaction.
        if (pending_transactions.size() >=
            chain_parameters.local_parameters.mempool_parameters
                .target_num_transactions_in_non_validator_retry_queue) {
          pending_transactions.erase(non_validator_transaction_id);
          pending_transaction_retry_queue.pop_front();
        } else {
          next_transaction.next_retry_block_number = current_block_number +
              chain_parameters.local_parameters.mempool_parameters.non_validator_retry_num_blocks;
          pending_transaction_retry_queue.pop_front();
          pending_transaction_retry_queue.emplace_back(non_validator_transaction_id);
        }
        continue;
      }

      // This transaction is still executable after enough blocks, meaning the validator we sent it
      // to must have failed to include it. Try and send to a different validator.
      if (!TrySubmitTransactionToNextValidator(next_transaction)) {
        // There were no more validators we could send this transaction to. Drop it.
        pending_transactions.erase(non_validator_transaction_id);
        pending_transaction_retry_queue.pop_front();
        continue;
      }

      // This transaction was successfully submitted to another validator. Queue it to be checked
      // again in a number of blocks.
      pending_transaction_retry_queue.pop_front();
      pending_transaction_retry_queue.emplace_back(non_validator_transaction_id);
    }

    pending_transactions_size = pending_transactions.size();
    return did_any_work;
  }

  void OnEpochStarted(ProposerThread, const EpochData& epoch_data) {
    // Acquire the lock over the shared state.
    std::lock_guard guard{lock};
    current_epoch = epoch_data;
  }

  void ReceivedMessage(ProposerThread, const Address&,
                       ForwardSignMerkleRootRequestMessage message) {
    // Acquire the lock over the shared state.
    std::lock_guard guard{lock};

    // A validator has sent us back a request for a client who sent this transaction to sign the
    // merkle root of the batch that included their transaction. Lookup the pending transaction.
    auto pending_transaction_it = pending_transactions.find(message.non_validator_transaction_id);
    if (pending_transaction_it == pending_transactions.end()) {
      // We have already removed this transaction from our mempool.
      return;
    }

    PendingTransaction& pending_transaction = pending_transaction_it->second;
    if (!pending_transaction.transaction.is_batched_transaction) {
      // This was not a batched transaction, so this is an invalid message.
      return;
    }

    // Forward this request to whoever submitted this transaction.
    callback_processor.RunSignMerkleRootRequestCallback(
        AnyThread{}, pending_transaction.transaction, std::move(message.request));
  }

  // We do not need to action these messages as they are sent to validators.
  void ReceivedMessage(ProposerThread, const Address&, SendMempoolTransactionRequestMessage) {}
  void ReceivedMessage(ProposerThread, const Address&, ForwardSignMerkleRootResponseMessage) {}

  // This must be called from the execution core whenever a block finishes.
  void LedgerBlockExecuted(ExecutionThread thread, LedgerBlockNumber ledger_block_number) {
    // Acquire the lock over the shared state. This is a fair mutex and the other methods on this
    // class are small, so we should not be blocked for long on this.
    std::lock_guard guard{lock};

    if (!current_epoch) {
      // We have not started an epoch yet. Note that epoch starts from the data chain proposer actor
      // and so this may be called before the epoch starts.
      return;
    }

    // Update the current block number.
    current_block_number = ledger_block_number;

    // Notify the transaction validator that this block has been executed.
    transaction_validator.LedgerBlockExecuted(thread, ledger_block_number);

    // Update our connected validators.
    connected_validators.clear();
    for (const Address& peer : protocol_outgoing_router.GetAllConnectedPeers()) {
      if (current_epoch->IsInCommittee(peer)) {
        connected_validators.emplace(peer);
      }
    }
  }

  std::uint64_t GetFirstValidatorIndexForTransaction(const MempoolTransaction& transaction) const {
    // We choose an initial validator based on the sender address, so that we try and send the same
    // sender to the same validator (letting the validator mempool be more effective).
    std::uint64_t first_sender_bytes;
    static_assert(sizeof(first_sender_bytes) <= sizeof(Address));
    memcpy(&first_sender_bytes, &transaction.transaction->from, sizeof(std::uint64_t));
    return first_sender_bytes % current_epoch->GetCommitteeSize();
  }

private:
  struct PendingTransaction {
    MempoolTransaction transaction;
    std::uint64_t voting_share_attempted = 0;
    std::uint64_t next_validator_index = 0;
    LedgerBlockNumber next_retry_block_number = 0;
    MempoolNonValidatorTransactionId non_validator_transaction_id;
  };

  ChainParameters chain_parameters;
  // We keep an owned protocol router as its use needs to be behind this class's lock.
  ProtocolOutgoingRouter protocol_outgoing_router;
  MempoolTransactionValidator transaction_validator;
  MempoolCallbackProcessor& callback_processor;
  // The non-validator mempool doesn't keep track of in-flight transactions, but does use this
  // tracker to see if transactions are executable against the current executed state (i.e. it keeps
  // it with no in-flight transactions).
  InFlightTransactionTracker transaction_tracker{chain_parameters};
  // This holds all transactions that have not been executed or dropped in the mempool.
  UnorderedMap<MempoolNonValidatorTransactionId, PendingTransaction> pending_transactions;
  std::atomic<std::uint64_t> pending_transactions_size = 0;
  // And this holds a queue of the pending transaction IDs, queued by their block number to retry.
  std::deque<MempoolNonValidatorTransactionId> pending_transaction_retry_queue;
  Optional<EpochData> current_epoch;
  UnorderedSet<HashableAddress> connected_validators;
  MempoolNonValidatorTransactionId next_non_validator_transaction_id = 0;
  LedgerBlockNumber current_block_number = 0;
  // This is a lock around all shared state in this class.
  FairMutex lock;

  // This will send the transaction to the next validator that is connected, until we have tried `f
  // + 1` validator voting share (of connected or disconnected).
  bool TrySubmitTransactionToNextValidator(PendingTransaction& transaction) {
    while (transaction.voting_share_attempted < kFPlusOneVotes) {
      // Try to send to another validator. We add to the attempted voting share whether the
      // validator is connected or not, as an offline validator counts as Byzantine, and Somnia
      // validators are required to be accessible by anybody.
      std::uint64_t validator_index =
          transaction.next_validator_index++ % current_epoch->GetCommitteeSize();
      Address validator_address = current_epoch->GetAddressForReplica(validator_index);
      transaction.voting_share_attempted += current_epoch->GetNumVotes(validator_index);
      if (connected_validators.contains(validator_address)) {
        // This next validator is connected. Send the transaction to this validator.
        SendMempoolTransactionRequestMessage message;
        message.encoded_transaction_data = transaction.transaction.encoded_transaction_data;
        message.is_batched_transaction = transaction.transaction.is_batched_transaction;
        message.non_validator_transaction_id = transaction.non_validator_transaction_id;
        protocol_outgoing_router.SendMessageToPeer<MempoolMessage>(validator_address,
                                                                   std::move(message));

        // And make sure we retry this transaction, in case this validator does not submit it.
        transaction.next_retry_block_number = current_block_number +
            chain_parameters.local_parameters.mempool_parameters.non_validator_retry_num_blocks;
        return true;
      }
    }

    // We have attempted to send to f + 1 voting share of validators with no success. Drop the
    // transaction.
    return false;
  }
};

}  // namespace somnia::mempool