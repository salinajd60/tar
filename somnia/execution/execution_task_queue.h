#pragma once

#include "somnia/lib/common.h"
#include "somnia/parameters/parameters.h"

namespace somnia {
struct WorldState;
struct TransactionExecutor;
}  // namespace somnia

namespace somnia {

// This is a task queue which can run arbitrary functions on the execution core, and queue back
// results that are then executed on the API threads.
struct ExecutionTaskQueue {
  using TaskLambda =
      MoveOnlyFunction<MoveOnlyFunction<void()>(const WorldState&, TransactionExecutor&)>;

  struct QueuedTask {
    std::string requester_info;
    TaskLambda task;
  };

  ExecutionTaskQueue(const ChainParameters& chain_parameters);

  // This is used by the APISharedResources to call a type-erased task, ran on the execution core,
  // which returns another function that is then executed on the API cores.
  void QueueTask(std::string requester_info, TaskLambda task);
  bool HasSpaceSpaceForTask() const;
  // This will drain all tasks without executing them or queuing up any results. The API calls this
  // before shutting down to make sure the execution core is finished with all tasks.
  void DrainTasks();
  // This is the called from the execution core to drain the tasks it needs to run. It returns true
  // if any tasks were ran.
  bool ExecutionCoreDrainTaskQueue(const WorldState& world_state,
                                   TransactionExecutor& transaction_executor);
  // This is called from all API threads while they are idling, to process the results.
  void ApiCoreDrainResultQueue();

private:
  ChainParameters chain_parameters;
  moodycamel::ConcurrentQueue<QueuedTask> task_queue;
  moodycamel::ConcurrentQueue<MoveOnlyFunction<void()>> result_queue;
  FastLock execution_core_lock;
};

}  // namespace somnia