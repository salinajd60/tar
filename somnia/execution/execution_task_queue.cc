#include "somnia/execution/execution_task_queue.h"
#include "somnia/execution/transaction_executor.h"
#include "somnia/state/execution_state.h"
#include <functional>

namespace somnia {

// TODO: these were copied from `api_dispatcher.cc`, review this metric and its naming.
inline HistogramMetric<double> kExecutionTaskQueueDrainMicros{"execution_task_queue_drain_ms",
                                                              {},
                                                              {
                                                                  1,           // 1 µs
                                                                  10,          // 10 µs
                                                                  100,         // 100 µs
                                                                  1'000,       // 1 ms
                                                                  10'000,      // 10 ms
                                                                  100'000,     // 100 ms
                                                                  1'000'000,   // 1 sec
                                                                  5'000'000,   // 5 sec
                                                                  60'000'000,  // 1 min
                                                              }};

inline GaugeMetric<std::uint64_t> kExecutionTaskQueueApproxSize{"execution_task_queue_approx_size"};

ExecutionTaskQueue::ExecutionTaskQueue(const ChainParameters& chain_parameters)
: chain_parameters{chain_parameters} {}

void ExecutionTaskQueue::QueueTask(std::string requester_info, TaskLambda task) {
  QueuedTask queued_task{std::move(requester_info), std::move(task)};
  task_queue.enqueue(std::move(queued_task));
  kExecutionTaskQueueApproxSize.Set(task_queue.size_approx());
}

bool ExecutionTaskQueue::HasSpaceSpaceForTask() const {
  if (task_queue.size_approx() <
      chain_parameters.local_parameters.api_parameters.maximum_queued_execution_tasks) {
    // We are still below budget.
    return true;
  }

  return false;
}

void ExecutionTaskQueue::DrainTasks() {
  // Take a lock on the execution core, so we know the execution core isn't in the middle of
  // running a task.
  std::lock_guard guard{execution_core_lock};

  QueuedTask task;
  while (task_queue.try_dequeue(task)) {
  }
}

bool ExecutionTaskQueue::ExecutionCoreDrainTaskQueue(const WorldState& world_state,
                                                     TransactionExecutor& transaction_executor) {
  // Take a lock on the execution core. This is uncontended unless the API is shutting down.
  std::lock_guard guard{execution_core_lock};

  // Run through the task queue until we have exceeded the target maximum time, or ran out of tasks.
  std::size_t num_tasks_dequeued = 0;
  MonotonicClock::duration total_time_elapsed = std::chrono::seconds(0);
  QueuedTask queued_task;
  while (total_time_elapsed < chain_parameters.local_parameters.api_parameters
                                  .api_execution_task_target_maximum_tick_time &&
         task_queue.try_dequeue(queued_task)) {
    // Execute the task, enqueueing the resulting lambda onto the result queue.
    auto elapsed_time =
        Time([&]() { result_queue.enqueue(queued_task.task(world_state, transaction_executor)); });
    num_tasks_dequeued++;
    total_time_elapsed += elapsed_time;

    if (UNLIKELY(elapsed_time >= chain_parameters.local_parameters.api_parameters
                                     .api_execution_task_long_request_duration)) {
      spdlog::warn("Execution task triggered by request {} took a long time to execute ({} ms).",
                   queued_task.requester_info, DurationToUnixMillis(elapsed_time));
    }
  }

  if (num_tasks_dequeued > 0) {
    // Only sample the drain time if there were tasks dequeued otherwise this histogram is dominated
    // by this being called in a spin loop.
    kExecutionTaskQueueDrainMicros.Observe(DurationToUnixMicros(total_time_elapsed));
  }
  kExecutionTaskQueueApproxSize.Set(task_queue.size_approx());
  return num_tasks_dequeued > 0;
}

void ExecutionTaskQueue::ApiCoreDrainResultQueue() {
  MoveOnlyFunction<void()> result;
  while (result_queue.try_dequeue(result)) {
    result();
  }
}

}  // namespace somnia