#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include <blockingconcurrentqueue.h>
#include <lightweightsemaphore.h>

namespace somnia {

// This is a MPMC queue with an approximate maximum capacity. Each element can consume an arbitrary
// amount of capacity (for example RAM size).
template <typename T>
struct BlockingMPMCQueue {
  explicit BlockingMPMCQueue(std::uint64_t approx_max_capacity)
  : approx_max_capacity{approx_max_capacity} {}

  inline bool force_non_blocking_enqueue(T&& item, std::uint64_t num_resources) {
    total_resources_enqueued.fetch_add(num_resources);
    return queue.enqueue(Element{num_resources, std::move(item)});
  }

  inline bool wait_enqueue(T&& item, std::uint64_t num_resources) {
    wait_for_enough_resources(num_resources);
    total_resources_enqueued.fetch_add(num_resources);
    return queue.enqueue(Element{num_resources, std::move(item)});
  }

  inline bool wait_enqueue(const T& item, std::uint64_t num_resources) {
    wait_for_enough_resources(num_resources);
    total_resources_enqueued.fetch_add(num_resources);
    return queue.enqueue(Element{num_resources, item});
  }

  template <typename U>
  inline bool try_dequeue(U& item) {
    static thread_local Element element;
    bool result = queue.try_dequeue(element);
    if (result) {
      // Notify the writers that there is now a space.
      write_semaphore.signal();

      // And move the element.
      total_resources_dequeued.fetch_add(element.num_resources);
      item = std::move(element.element);
    }
    return result;
  }

  template <typename U>
  inline bool wait_dequeue_timed(U& item, std::int64_t timeout_usecs) {
    static thread_local Element element;
    bool result = queue.wait_dequeue_timed(element, timeout_usecs);
    if (result) {
      // Notify the writers that there is now a space.
      write_semaphore.signal();

      // And move the element.
      total_resources_dequeued.fetch_add(element.num_resources);
      item = std::move(element.element);
    }
    return result;
  }

  template <typename U, typename Rep, typename Period>
  inline bool wait_dequeue_timed(U& item, std::chrono::duration<Rep, Period> const& timeout) {
    return wait_dequeue_timed(
        item, std::chrono::duration_cast<std::chrono::microseconds>(timeout).count());
  }

  std::uint64_t approx_num_resources_in_queue() const {
    std::uint64_t enqueued = total_resources_enqueued;
    std::uint64_t dequeued = total_resources_dequeued;
    if (enqueued < dequeued) {
      return 0;
    } else {
      return enqueued - dequeued;
    }
  }

private:
  struct Element {
    std::uint64_t num_resources;
    T element;
  };

  const std::uint64_t approx_max_capacity;
  moodycamel::BlockingConcurrentQueue<Element> queue;
  moodycamel::LightweightSemaphore write_semaphore;
  std::atomic<std::uint64_t> total_resources_enqueued = 0;
  std::atomic<std::uint64_t> total_resources_dequeued = 0;

  void wait_for_enough_resources(std::uint64_t num_resources) {
    while (true) {
      std::uint64_t num_resources_in_queue = approx_num_resources_in_queue();
      if (num_resources_in_queue > 0 &&
          num_resources_in_queue + num_resources > approx_max_capacity) {
        // There are already too many elements. Wait for a dequeue.
        write_semaphore.wait();
      } else {
        break;
      }
    }
  }
};

}  // namespace somnia