#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/mempool/mempool_common.h"
#include "somnia/state/balance_manager.h"
#include "somnia/state/execution_state.h"

namespace somnia::mempool {

inline PerEnumMetric<MempoolStatusCode, ThreadUnsafeCounterMetric<std::uint64_t>>
    kInFlightTransactionTrackerNonSimulatedResults{"mempool_transaction_tracker_non_simulated"};
inline PerEnumMetric<MempoolStatusCode, ThreadUnsafeCounterMetric<std::uint64_t>>
    kInFlightTransactionTrackerSimulatedResults{"mempool_transaction_tracker_simulated"};

// A non-pipelined blockchain knows the full state of the world at the time of proposal, so they
// can guarantee that only transactions that can be paid for are included, but a pipelined and
// parallel proposal chain like Somnia does not know the full state of the world at proposal time,
// making this more complicated.
//
// To predict if a transaction can be paid for, each validator keeps track of the transactions it
// believes are in-flight for each sender: transactions that have been added to this validators data
// chain, but not yet executed. Given this information, along with the current live account state at
// execution time, the validator can predict if a transaction can in-fact be paid for. A validator
// only keeps track of in-flight transactions submitted itself.
//
// For each unique sender account in-flight, we keep track of:
//
// * The total "cost" of all transactions in-flight, including transaction values and gas fees
//   assuming the full gas limit is used.
//
// * The in-flight transaction nonces. We only allow transactions with exactly incrementing nonces,
//   so this is just stored as a minimum nonce and a number of transactions.
//
// Combining this with the live account state then lets us determine if a new transaction will be
// executed.
//
// We can reliably know in-flight transactions from our own data chains, but if a transaction from
// this sender gets submitted from another validator or data chain, our own transactions which we
// believed will get submitted will no longer get submitted. If this happens, we get told about it
// at execution time, and we stop allowing transactions from this sender until all of our in-flight
// transactions have cleared out, allowing us to base our decisions on the latest account state.
//
// In order for this class to work properly, it must reliably be told the execution state of all
// transactions added to this tracker. We know this precisely as we are running our own data chain.
//
struct InFlightTransactionTracker {
  InFlightTransactionTracker(const ChainParameters& chain_parameters)
  : chain_parameters{chain_parameters} {}

  // This will try and add a new transaction to the tracker. If this results in `SUCCESS`, the
  // caller must guarantee that `TransactionExecuted` is eventually called for the same transaction.
  // The ordering of calls to `TransactionExecuted` compared to calls to `TryAddTransaction` does
  // not need to be retained.
  MempoolStatusCode TryAddTransaction(ExecutionThread, const WorldState& world_state,
                                      const TransactionView& transaction) {
    MempoolStatusCode result = TryAddTransactionInternal(world_state, transaction, false);
    kInFlightTransactionTrackerNonSimulatedResults.Get(result).Increment();
    return result;
  }
  MempoolStatusCode SimulateAddingTransaction(ExecutionThread, const WorldState& world_state,
                                              const TransactionView& transaction) {
    MempoolStatusCode result = TryAddTransactionInternal(world_state, transaction, true);
    kInFlightTransactionTrackerSimulatedResults.Get(result).Increment();
    return result;
  }

  // One of the transactions which passed `TryAddTransaction` has been executed. Remove it from our
  // in-flight transactions.
  void TransactionExecuted(ExecutionThread, const TransactionView& transaction,
                           const TransactionReceipt& receipt) {
    // Get the account state, which must exist as there must be an in-flight account.
    InFlightAccount& in_flight_account = in_flight_accounts.at(transaction.from);

    if (!receipt.TransactionShouldBeRecorded()) {
      // This transaction was included, and was then not able to be recorded. We should not have
      // allowed a transaction through `TryAddTransaction` where this is the case, so the sender
      // must have added a transaction via another data chain.
      //
      // In this case, we block all new transactions until all in-flight transactions from this
      // sender have been executed, so that we can then make decisions based on the latest executed
      // state.
      in_flight_account.is_blocked_until_no_in_flight = true;
    }

    // Then remove this transaction as an in-flight transaction.
    RELEASE_ASSERT(in_flight_account.num_transactions_in_flight > 0);
    if (in_flight_account.num_transactions_in_flight == 1) {
      // This was the final in-flight transaction from this account. Just remove the account state.
      in_flight_accounts.erase(transaction.from);
      return;
    }

    // Otherwise remove the in-flight transaction from this account.
    uint256 transaction_cost =
        transaction.value + (transaction.gas_price_limit * transaction.execution_gas_limit);
    RELEASE_ASSERT(in_flight_account.in_flight_cost >= transaction_cost);
    in_flight_account.in_flight_cost -= transaction_cost;
    in_flight_account.num_transactions_in_flight--;
    if (transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      in_flight_account.has_bls_link_in_flight = false;
    }
  }

  enum class ExecutionStatus {
    CAN_NEVER_BE_EXECUTED,
    CAN_BE_EXECUTED_NOW,
    COULD_BE_EXECUTED_IN_FUTURE
  };
  // Given a MempoolStatusCode from execution in this class, this returns if that means the
  // transaction can be executed now, at some point in the future, or never.
  static ExecutionStatus GetExecutionStatus(MempoolStatusCode status_code) {
    switch (status_code) {
    case MempoolStatusCode::HAS_IN_FLIGHT_TRANSACTIONS:
    case MempoolStatusCode::NONCE_TOO_LARGE:
    case MempoolStatusCode::GAS_PRICE_BELOW_DYNAMIC_FEE:
      return ExecutionStatus::COULD_BE_EXECUTED_IN_FUTURE;

    case MempoolStatusCode::NONCE_TOO_SMALL:
    case MempoolStatusCode::ACCOUNT_ALREADY_LINKED:
    case MempoolStatusCode::GAS_PRICE_BELOW_BASE_FEE:
      return ExecutionStatus::CAN_NEVER_BE_EXECUTED;

    case MempoolStatusCode::SUCCESS:
      return ExecutionStatus::CAN_BE_EXECUTED_NOW;

      // Although these status codes are technically `COULD_BE_EXECUTED_IN_FUTURE`, we reject them
      // as being unlikely to be executable any time soon.
    case MempoolStatusCode::NONCE_NOT_CLOSE_ENOUGH:
    case MempoolStatusCode::ACCOUNT_DOES_NOT_EXIST:
    case MempoolStatusCode::INSUFFICIENT_BALANCE:
      return ExecutionStatus::CAN_NEVER_BE_EXECUTED;
    default:
      RELEASE_ASSERT(false);
    }
  }

private:
  struct InFlightAccount {
    uint256 in_flight_cost = 0;
    std::uint64_t num_transactions_in_flight = 0;
    bool has_bls_link_in_flight = false;
    bool is_blocked_until_no_in_flight = false;
  };

  ChainParameters chain_parameters;
  UnorderedMap<HashableAddress, InFlightAccount> in_flight_accounts;

  MempoolStatusCode TryAddTransactionInternal(const WorldState& world_state,
                                              const TransactionView& transaction, bool simulate) {
    // Get or create the in-flight account state.
    InFlightAccount& in_flight_account = in_flight_accounts[transaction.from];

    if (in_flight_account.is_blocked_until_no_in_flight &&
        in_flight_account.num_transactions_in_flight > 0) {
      // This account has been blocked until there is no in-flight transactions. Don't let any more
      // transactions through.
      return MempoolStatusCode::HAS_IN_FLIGHT_TRANSACTIONS;
    }

    // Load the current state of this account.
    Optional<ExecutionAccountState> current_account_state =
        world_state.account_state.GetWithoutModifyingDatabase(transaction.from);
    if (!current_account_state) {
      // This account does not exist yet, but may in the future.
      return MempoolStatusCode::ACCOUNT_DOES_NOT_EXIST;
    }

    // See if the account has enough money for all in-flight transactions including this one.
    uint256 transaction_cost =
        transaction.value + (transaction.gas_price_limit * transaction.execution_gas_limit);
    if (current_account_state->GetBalance() < in_flight_account.in_flight_cost + transaction_cost) {
      // This account does not have enough money for all in-flight transactions including this one.
      return MempoolStatusCode::INSUFFICIENT_BALANCE;
    }

    if (transaction.gas_price_limit <
        world_state.chain_state.CurrentVersionedParameters().base_execution_gas_price) {
      return MempoolStatusCode::GAS_PRICE_BELOW_BASE_FEE;
    }

    if (transaction.gas_price_limit <
        world_state.chain_state.GetGasPriceOracle().ExecutionGasPrice()) {
      return MempoolStatusCode::GAS_PRICE_BELOW_DYNAMIC_FEE;
    }

    // Calculate the account nonce assuming all in-flight transactions get executed.
    std::uint64_t estimated_nonce_at_execution = current_account_state->account_transaction_nonce +
        in_flight_account.num_transactions_in_flight;

    if (transaction.nonce < estimated_nonce_at_execution) {
      // This transaction is under the estimated nonce, so will never be executed assuming the
      // in-flight transactions themselves get executed.
      return MempoolStatusCode::NONCE_TOO_SMALL;
    }

    if (transaction.nonce > estimated_nonce_at_execution +
            chain_parameters.local_parameters.mempool_parameters.max_allowed_nonce_gap) {
      // This transaction has a nonce which is too far away from the current account nonce. This
      // will reject the transaction coming into the mempool.
      return MempoolStatusCode::NONCE_NOT_CLOSE_ENOUGH;
    }

    if (transaction.nonce > estimated_nonce_at_execution) {
      // This transaction is over the estimated nonce, so it can't be executed next but may be able
      // to be executed in the future.
      return MempoolStatusCode::NONCE_TOO_LARGE;
    }

    if (transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      if (in_flight_account.has_bls_link_in_flight ||
          current_account_state->account_has_bls_key_linked) {
        // Assuming the in-flight transactions are executed, the account will already be BLS linked
        // by the time this transaction is executed.
        return MempoolStatusCode::ACCOUNT_ALREADY_LINKED;
      }
    }

    // If we assume all and only our in-flight transactions from this sender will be executed, this
    // transaction will be executable.
    if (simulate) {
      // We have been asked to only simulate the addition of this transaction, so stop here.
      return MempoolStatusCode::SUCCESS;
    }

    // Add it as an in-flight transaction.
    in_flight_account.num_transactions_in_flight++;
    in_flight_account.in_flight_cost += transaction_cost;
    if (transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      in_flight_account.has_bls_link_in_flight = true;
    }
    return MempoolStatusCode::SUCCESS;
  }
};

}  // namespace somnia::mempool