#pragma once
#include "somnia/event_loop/event_loop.h"
#include <uv.h>

namespace somnia::event_loop {

struct Timer {
  Timer(EventLoop& event_loop, std::function<void()> function) : function(std::move(function)) {
    timer = std::make_unique<uv_timer_t>();
    timer->data = this;
    uv_timer_init(event_loop.GetLoop(), timer.get());
  }

  NO_DISCARD static std::unique_ptr<Timer> CreateRepeatedTimer(EventLoop& event_loop,
                                                               MonotonicClock::duration interval,
                                                               std::function<void()> function) {
    auto timer = std::make_unique<Timer>(event_loop, std::move(function));
    timer->Start(interval, interval);
    return timer;
  }

  NO_DISCARD static std::unique_ptr<Timer> CreateOneOffTimer(EventLoop& event_loop,
                                                             MonotonicClock::duration delay,
                                                             std::function<void()> function) {
    auto timer = std::make_unique<Timer>(event_loop, std::move(function));
    timer->Start(delay, std::nullopt);
    return timer;
  }

  ~Timer() {
    Stop();
  }

  NON_COPYABLE_OR_MOVABLE(Timer);

  // This will cancel any previously started timer.
  void Start(MonotonicClock::duration one_off_delay, Optional<MonotonicClock::duration> interval) {
    uv_timer_start(
        timer.get(),
        [](uv_timer_t* handle) {
          if (handle->data == nullptr) {
            // This timer has been stopped.
            return;
          }

          Timer& timer = *static_cast<Timer*>(handle->data);
          timer.function();
        },
        DurationToUnixMillis(one_off_delay), interval ? DurationToUnixMillis(*interval) : 0);
  }

  void Stop() {
    if (has_been_stopped) {
      return;
    }
    has_been_stopped = true;

    // Clear the user data on the handle, to signify that we have stopped this timer.
    timer->data = nullptr;

    // Stop the timer.
    uv_timer_stop(timer.get());

    // Release the handle.
    uv_timer_t* released_timer = timer.release();

    // And asynchronously close that.
    uv_close(reinterpret_cast<uv_handle_t*>(released_timer), [](uv_handle_t* handle) {
      // And destroy the handle.
      uv_timer_t* timer = (uv_timer_t*)handle;
      delete timer;
    });
  }

private:
  friend struct EventLoop;

  std::unique_ptr<uv_timer_t> timer;
  std::function<void()> function;
  bool has_been_stopped = false;
};

}  // namespace somnia::event_loop