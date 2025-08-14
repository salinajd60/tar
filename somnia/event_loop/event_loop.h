#pragma once
#include "somnia/lib/common.h"
#include "somnia/lib/function_view.h"
#include "somnia/lib/metrics.h"

#include <uv.h>

namespace somnia::event_loop {

// This is a wrapper around a libuv event loop. It runs all events on a single thread. Events can be
// triggered using the other files in this module.
struct EventLoop {
  EventLoop(const std::string& name, bool add_idle_metric = true);
  ~EventLoop();

  NON_COPYABLE_OR_MOVABLE(EventLoop)

  // This will run the event loop until `running` is false.
  void BlockingRunEventLoop(const IsRunningFlag& running);
  void BlockingRunEventLoopForever();
  void BlockingRunEventForTime(MonotonicClock::duration time);
  void BlockingRunEventLoopUntilTrue(FunctionView<bool()> predicate);
  // This returns true if the predicate ends up true within the timeout.
  bool BlockingRunEventLoopUntilTrueWithTimeout(MonotonicClock::duration timeout,
                                                FunctionView<bool()> predicate);
  void NonBlockingRunSingleIteration();
  uv_loop_t* GetLoop();
  void Stop();
  void SetRepeatedTimer(MonotonicClock::duration interval, std::function<void()> function);

private:
  uv_loop_t loop;
  std::vector<std::unique_ptr<struct Timer>> owned_repeated_timers;
  bool has_been_stopped = false;
  std::unique_ptr<GaugeMetric<std::uint64_t>> idle_nanoseconds_metric;
};

}  // namespace somnia::event_loop