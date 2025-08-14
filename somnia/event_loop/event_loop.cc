#include "somnia/event_loop/event_loop.h"
#include "somnia/event_loop/timer.h"
#include <uv.h>

namespace somnia::event_loop {

EventLoop::EventLoop(const std::string& name, bool add_idle_metric) {
  // Disable the SIGPIPE signal. The TCP stack will return error codes instead.
  DisableSIGPIPE();

  // Create our event loop.
  int result = uv_loop_init(&loop);
  if (result < 0) {
    spdlog::error("Starting libuv loop failed: {}", uv_strerror(result));
    RELEASE_ASSERT(false && "libuv failed");
  }

  if (add_idle_metric) {
    // Create the metric which tracks how active this event loop is.
    idle_nanoseconds_metric = std::make_unique<GaugeMetric<std::uint64_t>>(
        "event_loop_idle_time_ns", MetricLabels{{"name", name}});

    // Configure it to collect metrics on idle time.
    result = uv_loop_configure(&loop, UV_METRICS_IDLE_TIME);
    RELEASE_ASSERT(result >= 0);

    // Start a timer to measure the idle time.
    SetRepeatedTimer(std::chrono::seconds(1), [this] {
      std::uint64_t nanoseconds_idle = uv_metrics_idle_time(&loop);
      idle_nanoseconds_metric->Set(nanoseconds_idle);
    });
  }
}

EventLoop::~EventLoop() {
  // Stop all of our owned repeated timers.
  owned_repeated_timers.clear();

  // Close all remaining libuv handles.
  uv_walk(
      &loop,
      [](uv_handle_t* handle, void* arg) {
        if (uv_is_closing(handle)) {
          return;
        }
        uv_close(handle, nullptr);
      },
      nullptr);

  // Drain the loop.
  uv_run(&loop, UV_RUN_DEFAULT);

  // Close the libuv loop.
  int result = uv_loop_close(&loop);
  if (result < 0) {
    spdlog::error("Closing libuv loop failed: {}", uv_strerror(result));
    RELEASE_ASSERT(false && "libuv failed");
  }
}

void EventLoop::BlockingRunEventLoop(const IsRunningFlag& running) {
  BlockingRunEventLoopUntilTrue([&]() { return !running; });
}

void EventLoop::BlockingRunEventLoopForever() {
  while (!has_been_stopped) {
    uv_run(&loop, UV_RUN_DEFAULT);
  }
}

void EventLoop::BlockingRunEventForTime(MonotonicClock::duration time) {
  // Start a repeated timer to interrupt the loop below (as it needs some event to re-run the loop).
  auto timer = Timer::CreateRepeatedTimer(*this, std::chrono::milliseconds(1), [&] {});
  auto start_time = MonotonicClock::now();
  while (MonotonicClock::now() < start_time + time && !has_been_stopped) {
    uv_run(&loop, UV_RUN_ONCE);
  }
}

void EventLoop::BlockingRunEventLoopUntilTrue(FunctionView<bool()> predicate) {
  // Start a timer to check the predicate, and stop the loop if so.
  bool running = true;
  auto timer = Timer::CreateRepeatedTimer(*this, std::chrono::milliseconds(10), [&]() {
    if (predicate()) {
      running = false;
    }
  });

  while (running && !has_been_stopped) {
    uv_run(&loop, UV_RUN_ONCE);
  }
}

bool EventLoop::BlockingRunEventLoopUntilTrueWithTimeout(MonotonicClock::duration timeout,
                                                         FunctionView<bool()> predicate) {
  bool running = true;
  // Start a one-off timer that stops the loop after the timeout.
  auto timeout_timer = Timer::CreateOneOffTimer(*this, timeout, [&]() { running = false; });
  // Start a timer to check the predicate, and stop the loop if so.
  auto pred_timer = Timer::CreateRepeatedTimer(*this, std::chrono::milliseconds(10), [&]() {
    if (predicate()) {
      running = false;
    }
  });

  while (running && !has_been_stopped) {
    uv_run(&loop, UV_RUN_ONCE);
  }

  // And return if the predicate ended up true.
  return predicate();
}

void EventLoop::NonBlockingRunSingleIteration() {
  uv_run(&loop, UV_RUN_NOWAIT);
}

uv_loop_t* EventLoop::GetLoop() {
  return &loop;
}

void EventLoop::Stop() {
  has_been_stopped = true;
  uv_stop(&loop);
}

void EventLoop::SetRepeatedTimer(MonotonicClock::duration interval,
                                 std::function<void()> function) {
  // Create a repeated timer, and then add it to our owned list, so the timer will last as long as
  // the event loop.
  owned_repeated_timers.emplace_back(
      Timer::CreateRepeatedTimer(*this, interval, std::move(function)));
}

}  // namespace somnia::event_loop