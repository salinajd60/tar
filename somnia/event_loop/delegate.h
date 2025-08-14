#pragma once
#include "somnia/event_loop/event_loop.h"
#include "somnia/lib/common.h"
#include <uv.h>

namespace somnia::event_loop {

// A Delegate can be created with a lambda, and then 'fired' from any thread. The lambda will be
// called at least once after firing the delegate, on the event loop thread.
struct Delegate {
  // This must be called on the loop thread.
  Delegate(EventLoop& event_loop, std::function<void()>&& function)
  : function(std::move(function)) {
    // Heap allocate the handle.
    handle = std::make_unique<uv_async_t>();

    // And set its data to us.
    handle->data = this;

    uv_async_init(event_loop.GetLoop(), handle.get(), [](uv_async_t* handle) {
      if (handle->data) {
        Delegate& delegate = *static_cast<Delegate*>(handle->data);
        delegate.function();
      }
      // else: Delegate has been destroyed, ignore
    });
  }

  // This must be called on the loop thread.
  ~Delegate() {
    // We release the handle before destroying it, as there could be an async send in flight.
    uv_async_t* released_handle = handle.release();

    // And clear the data so the callback knows that the delegate is destroyed.
    released_handle->data = nullptr;

    // And then request a close on the handle.
    uv_close(reinterpret_cast<uv_handle_t*>(released_handle),
             [](uv_handle_t* handle) { delete reinterpret_cast<uv_async_t*>(handle); });
  }

  NON_COPYABLE_OR_MOVABLE(Delegate);

  // This can be called from any thread.
  void FireDelegate() {
    uv_async_send(handle.get());
  }

private:
  friend struct EventLoop;

  std::unique_ptr<uv_async_t> handle;
  std::function<void()> function;
};

}  // namespace somnia::event_loop