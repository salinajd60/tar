#pragma once

#include "somnia/disruptor/sequence.h"
#include "somnia/lib/common.h"

namespace somnia::disruptor {

struct Consumer {
  Consumer(SequenceCounter& published_cursor) {
    // The consumer is at least dependent on the publisher.
    required_dependency_sequence_counters.emplace_back(&published_cursor);
  }

  void AddDependency(Consumer& consumer) {
    required_dependency_sequence_counters.emplace_back(&consumer.GetConsumedSequenceCounter());
  }

  void Stop() {
    running = false;
  }

  Optional<std::pair<Sequence, std::uint64_t>>
  BlockingWaitForNextElement(Optional<MonotonicClock::duration> timeout = std::nullopt) {
    return BlockingWaitForNextElement(timeout, [] { std::this_thread::yield(); });
  }

  template <typename YieldFunc>
  Optional<std::pair<Sequence, std::uint64_t>>
  BlockingWaitForNextElement(Optional<MonotonicClock::duration> timeout, YieldFunc&& yield) {
    // We want to try and consume at least the next sequence, after the one we have already
    // consumed.
    Sequence next_element_to_consume = consumed_sequence.GetSequence() + 1;

    // Wait until at least this element is available.
    Optional<Sequence> highest_available_sequence =
        WaitFor(next_element_to_consume, timeout, std::forward<YieldFunc>(yield));
    if (UNLIKELY(!highest_available_sequence)) {
      // This consumer has now stopped, or the wait timed out.
      return std::nullopt;
    }
    DEBUG_ASSERT(*highest_available_sequence >= next_element_to_consume);

    // See how many elements are in fact available.
    std::uint64_t num_available_elements_to_consume =
        *highest_available_sequence - next_element_to_consume + 1;

    // And return this.
    return std::pair{next_element_to_consume, num_available_elements_to_consume};
  }

  void MarkAsConsumed(Sequence last_consumed_sequence) {
    consumed_sequence.SetSequence(last_consumed_sequence);
  }

  SequenceCounter& GetConsumedSequenceCounter() {
    return consumed_sequence;
  }

  std::uint64_t GetNumConsumableItems() const {
    // Find the highest available dependency sequence counter.
    Sequence highest_available =
        SequenceCounter::GetMinimumCounter(required_dependency_sequence_counters);
    // We can consume between our current consumed counter and this counter.
    return highest_available - consumed_sequence.GetSequence();
  }

private:
  IsRunningFlag running = true;
  SequenceCounter consumed_sequence;
  std::vector<const SequenceCounter*> required_dependency_sequence_counters;

  // This will wait for a sequence >= `minimum_sequence` to become available, and return the maximum
  // sequence available.
  template <typename YieldFunc>
  Optional<Sequence> WaitFor(Sequence minimum_sequence, Optional<MonotonicClock::duration> timeout,
                             YieldFunc&& yield) {
    Sequence highest_available =
        SequenceCounter::GetMinimumCounter(required_dependency_sequence_counters);
    if (LIKELY(highest_available >= minimum_sequence)) {
      // There are elements to consume.
      return highest_available;
    }

    // We need to wait for more elements to be produced. Record the start time if we are running
    // with a timeout.
    Optional<MonotonicClock::time_point> start_time;
    if (timeout && timeout->count() != 0) {
      start_time = MonotonicClock::now();
    }

    // And then loop until we have items to consume.
    do {
      yield();
      highest_available = SequenceCounter::GetMinimumCounter(required_dependency_sequence_counters);

      if (!running) {
        // We are no longer running.
        return std::nullopt;
      }

      if (timeout &&
          (timeout->count() == 0 || ((MonotonicClock::now() - *start_time) >= *timeout))) {
        // We have timed out.
        return std::nullopt;
      }
    } while (UNLIKELY(highest_available < minimum_sequence));

    return highest_available;
  }
};

}  // namespace somnia::disruptor