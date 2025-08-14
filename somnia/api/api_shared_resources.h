#pragma once

#include "api_filter.h"
#include "api_host_interface.h"
#include "somnia/api/api_common.h"
#include "somnia/api/api_encoding.h"
#include "somnia/execution/execution_task_queue.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/history/historical_state_executor.h"
#include "somnia/history/history_reader.h"
#include "somnia/history/state_subscriber.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/mempool/mempool.h"
#include "somnia/parameters/parameters.h"
#include "somnia/storage/storage_database.h"

namespace somnia::api {

// This is the shared state required by the API handlers. It manages thread-safe access to the
// appropriate components.
struct APISharedResources {
  // The following state is single-threaded, and we protect it with a lock.
  struct State {
    APIHostInterface& host_interface;
    history::HistoryStateSubscriber& history_state_subscriber;
    APISubscriber& subscriber;
    APIFilterManager& filter_manager;
  };

  APISharedResources(const ChainParameters& chain_parameters, APIHostInterface& host_interface,
                     history::HistoryStateSubscriber& history_state_subscriber,
                     ExecutionTaskQueue& execution_task_queue, APISubscriber& subscriber,
                     APIFilterManager& filter_manager, mempool::Mempool& mempool,
                     history::HistoryReader& history_reader,
                     history::HistoricalStateExecutor& historical_state_executor,
                     const SharedWorldState& shared_world_state)
  : chain_parameters{chain_parameters}
  , execution_task_queue{execution_task_queue}
  , mempool{mempool}
  , history_reader{history_reader}
  , historical_state_executor{historical_state_executor}
  , shared_world_state{shared_world_state}
  , single_threaded_state{host_interface, history_state_subscriber, subscriber, filter_manager} {}

  ~APISharedResources() {
    // Drain all tasks in the execution task queue so the execution core does not run any of the
    // queued callbacks anymore.
    execution_task_queue.DrainTasks();
  }

  // These methods are thread-safe functions on the host interface, so we can expose them
  // directly.
  bool NodeIsReady() const {
    return single_threaded_state.host_interface.NodeIsReady();
  }

  // The history reader is fully thread safe so it does not need to be behind a lock.
  history::HistoryReader& GetHistoryReader() {
    return history_reader;
  }

  // This can be used to access fully thread-safe methods on the world state.
  SharedWorldState& GetSharedWorldState() {
    return shared_world_state;
  }

  // This will load account data for an address at a specific block label. It will use the
  // historical state reader if a historical block is requested, otherwise it will use the latest
  // state via the execution core.
  void
  LookupAccountState(const RequestDetails& request_details, const Address& address,
                     const BlockLabel& block_label,
                     std::function<void(RPCResult<Optional<ExecutionAccountState>>)> on_response) {
    if (block_label.block_number) {
      // Run the request using a historical reader.
      RunOnHistoricalState(
          *block_label.block_number,
          [address, on_response = std::move(on_response)](
              RPCResult<WorldStateHistoricalReader&> historical_reader) {
            if (!historical_reader) {
              on_response(historical_reader.error());
              return;
            }

            // Then load the account data in question.
            Result<Optional<ExecutionAccountState>> account_state =
                historical_reader->account_state.GetValue(address);
            if (!account_state) {
              on_response(RPCError::ShouldProxy("could not load historical state"));
              return;
            }

            // Respond with the account.
            on_response(*account_state);
          });
    } else {
      // Otherwise the request is for the latest state. Lookup the account on the execution core.
      RunOnExecutionCore(
          request_details,
          [address](const WorldState& world_state,
                    const auto&) -> RPCResult<Optional<ExecutionAccountState>> {
            return world_state.account_state.GetWithoutModifyingDatabase(address);
          },
          std::move(on_response));
    }
  }

  void
  AddNonBatchedTransactionToMempool(std::vector<std::uint8_t> encoded_single_transaction_bundle,
                                    mempool::MempoolSubmissionCallback submission_callback) {
    mempool.AddNonBatchedTransaction(mempool::AnyThread{},
                                     std::move(encoded_single_transaction_bundle),
                                     std::move(submission_callback));
  }

  void AddBatchedTransactionToMempool(
      std::vector<std::uint8_t> encoded_batched_transaction_data,
      mempool::MempoolSubmissionCallback submission_callback,
      mempool::SignMerkleRootRequestCallback sign_merkle_root_request_callback) {
    mempool.AddBatchedTransaction(mempool::AnyThread{}, std::move(encoded_batched_transaction_data),
                                  std::move(submission_callback),
                                  std::move(sign_merkle_root_request_callback));
  }

  void SubmitMerkleRootToMempool(mempool::SignMerkleRootResponse response) {
    mempool.SubmitMerkleRoot(mempool::AnyThread{}, std::move(response));
  }

  // This will run `func` on the execution core, and then pass the result back to one of the API
  // threads to execute `OnResult` with.
  template <typename Func, typename OnResult>
  void RunOnExecutionCore(RequestDetails request_details, Func&& func, OnResult&& on_result) {
    using ResultType =
        std::decay_t<std::invoke_result_t<Func, const WorldState&, TransactionExecutor&>>;
    static_assert(std::is_invocable_v<OnResult, ResultType>);

    // See if we can fit this request in the task queue, and return an error if not.
    if (!execution_task_queue.HasSpaceSpaceForTask()) {
      on_result(RPCError("unable to schedule execution request on the node"));
      return;
    }

    // Set a generous server-side timeout for this request.
    RealClock::time_point timeout_time = RealClock::now() +
        chain_parameters.local_parameters.api_parameters.execution_task_request_timeout;

    // Enqueue a lambda onto the execution core which calls func, and returns a lambda which
    // then processes on_result on an API core.
    execution_task_queue.QueueTask(
        request_details.GetRequestId(),
        [func = std::forward<Func>(func), on_result = std::forward<OnResult>(on_result),
         timeout_time](const WorldState& world_state,
                       TransactionExecutor& transaction_executor) mutable {
          ResultType result;
          // Check if we've timed out this task.
          if (RealClock::now() > timeout_time) {
            // We've passed our timeout. Return an error without running the request.
            result = RPCError("Server timed out request");
          } else {
            // Call the function on the execution core.
            result = func(world_state, transaction_executor);
          }

          // And return a type-erased lambda which processes the result, on an API core.
          return [on_result = std::move(on_result), result = std::move(result)] mutable {
            on_result(std::move(result));
          };
        });
  }

  // This will run `func` on an arbitrary background thread with a historical reader setup to read
  // from this block number.
  template <typename Func>
  void RunOnHistoricalState(LedgerBlockNumber ledger_block_number, Func&& func) {
    static_assert(std::is_invocable_v<Func, RPCResult<WorldStateHistoricalReader&>>);

    // Enqueue the historical request using the historical state executor.
    historical_state_executor.EnqueueHistoricalStateRequest(
        ledger_block_number,
        [func = std::forward<Func>(func)](Result<WorldStateHistoricalReader&> historical_reader) {
          if (historical_reader) {
            func(*historical_reader);
          } else {
            func(RPCError::ShouldProxy("unable to load historical state"));
          }
        });
  }

  // This will give access to the single-threaded state under a recursive lock.
  template <typename Func>
  auto Modify(Func&& func) {
    // We only take the lock on the outer-most call frame from this thread, so that Modify can be
    // called within another call to Modify.
    if (thread_in_modify) {
      // We are already in a modified call frame, so we already hold the lock.
      return func(single_threaded_state);
    }

    // We are not already in a modify. Acquire the lock.
    thread_in_modify = true;
    std::lock_guard guard{lock};

    // And run the callback, releasing thread_in_modify when it is finished.
    if constexpr (!std::is_same_v<void, decltype(func(single_threaded_state))>) {
      auto result = func(single_threaded_state);
      thread_in_modify = false;
      return result;
    } else {
      func(single_threaded_state);
      thread_in_modify = false;
    }
  }

private:
  ChainParameters chain_parameters;
  ExecutionTaskQueue& execution_task_queue;
  mempool::Mempool& mempool;
  history::HistoryReader& history_reader;
  history::HistoricalStateExecutor& historical_state_executor;
  SharedWorldState shared_world_state;
  FastLock lock;
  State single_threaded_state;
  static inline thread_local bool thread_in_modify = false;
};

}  // namespace somnia::api