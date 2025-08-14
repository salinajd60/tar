#pragma once

#include "function_view.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include <assert.h>
#include <blockingconcurrentqueue.h>
#include <atomic>
#include <future>
#include <optional>
#include <string_view>
#include <thread>
#include <typeinfo>
#include <variant>
#include <vector>

namespace somnia {

template <typename Input, typename Output = void>
struct BackgroundTask {
  static constexpr bool kHasOutput = !std::is_same_v<Output, void>;
  using TaskFunction = std::function<Output(Input&&)>;

  BackgroundTask(const std::string& name, std::size_t max_input_queue_size)
  : name{name}
  , input_queue{max_input_queue_size}
  , input_queue_size_metric{"background_task_input_queue_size", {{"name", name}}}
  , output_queue_size_metric{"background_task_output_queue_size", {{"name", name}}}
  , active_time_metric{"background_task_active_time", {{"name", name}}} {}

  BackgroundTask(const std::string& name, std::size_t max_input_queue_size)
    requires(!kHasOutput)
  : BackgroundTask(name, max_input_queue_size, 0) {}

  ~BackgroundTask() {
    Stop();
  }

  NON_COPYABLE_OR_MOVABLE(BackgroundTask);

  void Start(TaskFunction func) {
    RELEASE_ASSERT(!task_function);
    task_function = std::move(func);

    // Start the background thread.
    background_thread =
        std::make_unique<BackgroundThread>(name, [this](const IsRunningFlag& running) {
          while (running.load(std::memory_order_relaxed)) {
            this->RunBackgroundTick();
          }
        });
  }

  void Stop() {
    // Stop the background thread if it is running.
    background_thread->Stop();
  }

  bool IsSpaceForInput() const {
    return input_queue.size_approx() < input_queue.max_capacity();
  }

  void AddInput(Input&& input) {
    input_queue.wait_enqueue(std::move(input));
    input_queue_size_metric.Set(input_queue.size_approx());
  }

  template <typename Func>
  void CollectOutputs(Func&& func)
    requires(kHasOutput)
  {
    output_queue_size_metric.Set(output_queue.size_approx());
    Output output;
    while (output_queue.try_dequeue(output)) {
      func(std::move(output));
    }
  }

  const IsRunningFlag& IsRunning() const {
    return background_thread->IsRunning();
  }

private:
  std::string name;
  moodycamel::BlockingReaderWriterCircularBuffer<Input> input_queue;
  std::conditional_t<kHasOutput, moodycamel::ReaderWriterQueue<Output>, std::size_t> output_queue;
  TaskFunction task_function;
  GaugeMetric<std::uint64_t> input_queue_size_metric;
  GaugeMetric<std::uint64_t> output_queue_size_metric;
  ThreadUnsafeCounterMetric<std::uint64_t> active_time_metric;
  std::unique_ptr<BackgroundThread> background_thread;

  void RunBackgroundTick() {
    DEBUG_ASSERT(task_function);
    Input message;
    if (input_queue.wait_dequeue_timed(message, std::chrono::milliseconds(5))) {
      if constexpr (kHasOutput) {
        Output output;
        active_time_metric.Increment(
            TimeCycles([&] { output = task_function(std::move(message)); }));
        output_queue.enqueue(std::move(output));
      } else {
        active_time_metric.Increment(TimeCycles([&] { task_function(std::move(message)); }));
      }
    }
  }
};

struct BackgroundShardedExecutor {
  BackgroundShardedExecutor(const std::string& name, std::uint64_t num_workers) {
    // Create the background task workers.
    for (std::size_t i = 0; i < num_workers; i++) {
      workers.emplace_back(std::make_unique<Worker>());
    }

    // Then start each background thread.
    for (std::size_t worker_index = 0; worker_index < workers.size(); worker_index++) {
      std::string worker_name = fmt::format("{}_{}", name, worker_index);
      workers[worker_index]->active_time_metric.emplace("background_task_active_time",
                                                        MetricLabels{{"name", worker_name}});
      workers[worker_index]->background_thread.emplace(
          worker_name, [this, worker_index](const IsRunningFlag& running) {
            Worker& worker = *workers[worker_index];
            while (running) {
              Task next_task;
              while (!task_queue.wait_dequeue_timed(next_task, std::chrono::milliseconds(10))) {
                // If we are not running, then we should stop.
                if (!running) {
                  return;
                }
              }
              if (!running) {
                break;
              }
              worker.active_time_metric->Increment(TimeCycles([&] { next_task(); }));
              if (!running) {
                break;
              }
            }
          });
    }
  }

  // This cannot be destructed while a `ParallelForEachIndex` is in progress.
  ~BackgroundShardedExecutor() {
    // Stop each worker by marking the background thread as stopped, and then notifying the
    // condition variable to wake them up.
    for (auto& worker : workers) {
      // Then signal that we should stop the worker once it wakes up.
      worker->background_thread->SignalStopRunning();
    }

    // Then actually stop each thread.
    for (auto& worker : workers) {
      worker->background_thread.reset();
    }
  }

  std::size_t NumWorkers() const {
    return workers.size();
  }

  void ParallelForEachIndex(std::size_t from, std::size_t to,
                            FunctionView<void(std::size_t, std::size_t)> function) {
    ParallelForEachIndexAsync(from, to, function)->get_future().get();
  }

  // This can be called from any thread, and will run the function on a background worker thread.
  NO_DISCARD std::shared_ptr<std::packaged_task<void()>>
  ParallelForEachIndexAsync(std::size_t from, std::size_t to,
                            FunctionView<void(std::size_t, std::size_t)> function) {
    // Calculate how many indices will be done on each worker.
    std::uint64_t num_indices_per_worker = IntCeilDiv(to - from, workers.size());

    std::shared_ptr<std::atomic<std::size_t>> tasks =
        std::make_shared<std::atomic<std::size_t>>(workers.size());
    std::shared_ptr<std::packaged_task<void()>> promise =
        std::make_shared<std::packaged_task<void()>>([]() {});

    // Add the indices to each worker.
    for (std::size_t worker_index = 0; worker_index < workers.size(); ++worker_index) {
      // Find the index range for this worker.
      std::size_t worker_from = from + worker_index * num_indices_per_worker;
      std::size_t worker_to = from + (worker_index + 1) * num_indices_per_worker;
      worker_from = std::min<std::size_t>(worker_from, to);
      worker_to = std::min<std::size_t>(worker_to, to);

      std::function<void()> task = [worker_from, worker_to, function, tasks, promise]() {
        // Execute the work for this worker.
        function(worker_from, worker_to);

        // If this was the last worker to finish, then we can set the promise.
        if (tasks->fetch_sub(1) == 1) {
          (*promise)();
        }
      };

      task_queue.enqueue(std::move(task));
    }

    return promise;
  }

private:
  struct Worker {
    Optional<BackgroundThread> background_thread;
    Optional<ThreadUnsafeCounterMetric<std::uint64_t>> active_time_metric;
  };

  std::vector<std::unique_ptr<Worker>> workers;

  using Task = std::function<void()>;
  moodycamel::BlockingConcurrentQueue<Task> task_queue;
};

}  // namespace somnia
