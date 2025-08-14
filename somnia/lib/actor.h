#pragma once

#include "somnia/event_loop/delegate.h"
#include "somnia/event_loop/event_loop.h"
#include "somnia/lib/address.h"
#include "somnia/lib/blocking_mpmc_queue.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include <atomic>
#include <vector>

namespace somnia {

struct ActorBase {
  virtual ~ActorBase() = default;
  virtual void StartActor() = 0;
  virtual void NotifyActorToStop() = 0;
  virtual void StopActor() = 0;
};

struct NoInputQueue {};

template <typename InputType = NoInputQueue>
struct Actor : public ActorBase {
  using Input = InputType;

  Actor(const std::string& name, std::size_t max_input_queue_num_resources)
  : event_loop{name}
  , name{name}
  , input_queue{max_input_queue_num_resources}
  , input_queue_size_metric{"actor_input_queue_size_constant", {{"name", name}}}
  , input_queue_latency_metric{"actor_input_queue_latency",
                               {{"name", name}},
                               {0.001, 0.01, 0.05, 0.1, 0.3, 0.5, 1.0, 1.5, 2.0, 5.0, 10.0, 15.0,
                                20.0}}
  , time_spent_input_metric{"actor_time_spent_input", {{"name", name}}}
  , time_spent_tick_metric{"actor_time_spent_tick", {{"name", name}}}
  , drain_inputs_delegate{event_loop, [this] { DrainInputs(); }} {}

  ~Actor() {
    background_thread.reset();
  }

  void StartActor() override {
    RELEASE_ASSERT(!background_thread);
    background_thread =
        std::make_unique<BackgroundThread>(name, [this](const IsRunningFlag& running) {
          this->OnStart();
          event_loop.BlockingRunEventLoop(running);
          this->OnStop();
        });
  }

  void NotifyActorToStop() override {
    RELEASE_ASSERT(background_thread);
    background_thread->SignalStopRunning();
  }

  void StopActor() override {
    // Stop the background thread.
    RELEASE_ASSERT(background_thread);
    background_thread->Stop();
  }

  bool IsPaused() const {
    return is_paused;
  }

  void PauseActor() {
    RELEASE_ASSERT(!is_paused);
    is_paused = true;
  }

  void ResumeActor() {
    RELEASE_ASSERT(is_paused);
    is_paused = false;

    // Drain any inputs added while the actor was paused.
    drain_inputs_delegate.FireDelegate();
  }

  NON_COPYABLE_OR_MOVABLE(Actor)

  void BlockingSend(Input input) {
    input_queue.wait_enqueue(CreateQueuedInput(std::move(input)), 1);
    drain_inputs_delegate.FireDelegate();
    input_queue_size_metric.Set(input_queue.approx_num_resources_in_queue());
  }

  void ForceNonBlockingSend(Input input) {
    input_queue.force_non_blocking_enqueue(CreateQueuedInput(std::move(input)), 1);
    drain_inputs_delegate.FireDelegate();
    input_queue_size_metric.Set(input_queue.approx_num_resources_in_queue());
  }

  const IsRunningFlag& GetIsRunningFlag() {
    return background_thread->IsRunning();
  }

protected:
  event_loop::EventLoop event_loop;

  // By default the actor does not tick.
  void SetTickInterval(MonotonicClock::duration duration) {
    RELEASE_ASSERT(!has_set_tick_interval);
    has_set_tick_interval = true;

    // Start a timer on the event loop to tick.
    event_loop.SetRepeatedTimer(duration, [this] {
      if (!is_paused) {
        time_spent_tick_metric.Increment(TimeMethodSeconds([&]() { Tick(); }));
      }
    });
  }

private:
  struct QueuedInput {
    Input input;
    Optional<MonotonicClock::time_point> queue_time;
  };
  std::string name;
  BlockingMPMCQueue<QueuedInput> input_queue;
  GaugeMetric<std::uint64_t> input_queue_size_metric;
  HistogramMetric<double> input_queue_latency_metric;
  ThreadUnsafeCounterMetric<double> time_spent_input_metric;
  ThreadUnsafeCounterMetric<double> time_spent_tick_metric;
  event_loop::Delegate drain_inputs_delegate;
  bool has_set_tick_interval = false;
  std::unique_ptr<BackgroundThread> background_thread;
  std::atomic_bool is_paused = false;

  virtual void OnStart() {}
  virtual void OnStop() {}
  virtual void Tick() {}
  virtual void ProcessInput(Input&& input) {}

  QueuedInput CreateQueuedInput(Input&& input) {
    QueuedInput queued_input;
    // Sample the latency of every N inputs.
    static thread_local std::size_t total_num_queued_inputs = 0;
    if (total_num_queued_inputs++ % 64 == 0) {
      queued_input.queue_time = MonotonicClock::now();
    }
    queued_input.input = std::move(input);
    return queued_input;
  }

  void DrainInputs() {
    QueuedInput message;
    while (!is_paused && input_queue.try_dequeue(message)) {
      auto queued_time = message.queue_time;
      time_spent_input_metric.Increment(
          TimeMethodSeconds([&]() { ProcessInput(std::move(message.input)); }));
      input_queue_size_metric.Set(input_queue.approx_num_resources_in_queue());
      if (queued_time) {
        input_queue_latency_metric.Observe(
            DurationToDoubleSeconds(MonotonicClock::now() - *queued_time));
      }
    }
  }
};

// This an implementation of ActorBase which runs N actors, and sends inputs to different shards.
template <typename ActorShard>
struct ShardedActor : public ActorBase {
  using Input = typename ActorShard::Input;

  template <typename... ActorArgs>
  ShardedActor(const std::string& name, std::size_t num_shards, ActorArgs&&... actor_args) {
    // Create the shards.
    for (std::size_t i = 0; i < num_shards; i++) {
      shards.emplace_back(std::make_unique<ActorShard>(fmt::format("{}_{}", name, i),
                                                       std::forward<ActorArgs>(actor_args)...));
    }
  }

  void StartActor() override {
    // Start each shard.
    for (const auto& shard : shards) {
      shard->StartActor();
    }
  }

  void NotifyActorToStop() override {
    // Notify each shard.
    for (const auto& shard : shards) {
      shard->NotifyActorToStop();
    }
  }

  void StopActor() override {
    // Stop each shard.
    for (const auto& shard : shards) {
      shard->StopActor();
    }
  }

  void BlockingSend(Input&& input) {
    Optional<std::size_t> index = GetShardIndex(input);
    if (index) {
      // Send the input to this single shard.
      shards[*index % shards.size()]->BlockingSend(std::move(input));
    } else {
      // Send the input to all shards.
      for (auto& shard : shards) {
        shard->BlockingSend(input);
      }
    }
  }

  void ForceNonBlockingSend(Input&& input) {
    Optional<std::size_t> index = GetShardIndex(input);
    if (index) {
      // Send the input to this single shard.
      shards[*index % shards.size()]->ForceNonBlockingSend(std::move(input));
    } else {
      // Send the input to all shards.
      for (auto& shard : shards) {
        shard->ForceNonBlockingSend(input);
      }
    }
  }

protected:
  // This must return an integer to be used to send an input to a given shard, or nullopt to send
  // the input to all shards.
  virtual Optional<std::size_t> GetShardIndex(const Input& input) = 0;

private:
  std::vector<std::unique_ptr<ActorShard>> shards;
};

struct ActorManager {
  void RegisterActor(ActorBase& actor) {
    actors.emplace_back(&actor);
  }

  void StartActors() {
    for (auto* actor : actors) {
      actor->StartActor();
    }
  }

  void StopActors() {
    // Notify all actors before blocking on any of them shutting down.
    for (auto* actor : actors) {
      actor->NotifyActorToStop();
    }
    for (auto* actor : actors) {
      actor->StopActor();
    }
  }

private:
  std::vector<ActorBase*> actors;
};

}  // namespace somnia
