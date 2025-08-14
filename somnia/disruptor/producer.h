#pragma once

#include "somnia/disruptor/consumer.h"
#include "somnia/disruptor/sequence.h"
#include "somnia/lib/common.h"
#include "somnia/lib/mmap_buffer.h"
#include <atomic>

namespace somnia::disruptor {

struct Producer {
  Producer(std::uint64_t capacity) : capacity{static_cast<std::int64_t>(capacity)} {}

  NON_COPYABLE_OR_MOVABLE(Producer);

  void AddConsumer(Consumer& consumer) {
    consumers.emplace_back(&consumer.GetConsumedSequenceCounter());
  }

  SequenceCounter& GetPublishedCursor() {
    return published_cursor;
  }

  inline Sequence GetNextSequenceToClaim() const {
    return next_sequence_to_claim.load(std::memory_order_relaxed);
  }

  std::uint64_t GetNumKnownPublishableElements() const {
    // We know, without checking again, that >= `last_consumed_sequence` sequences have been
    // consumed. This means that we know, without checking, that we could publish this many
    // elements.
    std::int64_t elements = 1 + last_consumed_sequence - GetNextSequenceToClaim() + capacity;
    return std::max<std::int64_t>(elements, 0);
  }

  std::uint64_t GetTruePublishableElements() const {
    // Find the actual consumed sequence.
    Sequence consumed_sequence = SequenceCounter::GetMinimumCounter(consumers);
    std::int64_t elements = 1 + consumed_sequence - GetNextSequenceToClaim() + capacity;
    return std::max<std::int64_t>(elements, 0);
  }

  void WaitForSequenceNumberToBePublishable(Sequence sequence) {
    // In order to publish to this sequence, the consumers must have consumed more than this
    // sequence minus the capacity of the ring buffer, otherwise we would overwrite them.
    Sequence minimum_consumed_sequence = sequence - capacity;

    if (UNLIKELY(minimum_consumed_sequence > last_consumed_sequence)) {
      // We need to use a sequence number after the last one we know has been fully consumed. Loop
      // until the consumers have consumed this amount.
      while (true) {
        last_consumed_sequence = SequenceCounter::GetMinimumCounter(consumers);
        if (LIKELY(minimum_consumed_sequence <= last_consumed_sequence)) {
          // The consumers have now consumed enough.
          break;
        } else {
          // We need to wait for the consumers to consume more.
          std::this_thread::yield();
        }
      }
    }
  }

  Sequence BlockingClaim(std::size_t count) {
    // In order to claim this many slots, we need to wait for the last sequence to be publishable.
    Sequence last_sequence = next_sequence_to_claim + count - 1;

    // Wait for this to be publishable.
    WaitForSequenceNumberToBePublishable(last_sequence);

    // Then remember that we have claimed this sequence.
    Sequence sequence_we_are_claiming = GetNextSequenceToClaim();
    next_sequence_to_claim.store(sequence_we_are_claiming + static_cast<std::int64_t>(count),
                                 std::memory_order_relaxed);
    return sequence_we_are_claiming;
  }

  void Commit(Sequence sequence, std::size_t count) {
    // Update the published cursor to point to the last published element.
    published_cursor.SetSequence(sequence + count - 1);
    DEBUG_ASSERT(published_cursor.GetSequence() + 1 == next_sequence_to_claim);
  }

  template <typename FillElements>
  void BlockingPublish(std::size_t count, FillElements&& fill_elements) {
    // Claim the elements.
    Sequence start_sequence = BlockingClaim(count);

    // Then run the handler to fill the published elements.
    fill_elements(start_sequence);

    // Then commit the elements.
    Commit(start_sequence, count);
  }

private:
  const std::int64_t capacity;
  std::atomic<Sequence> next_sequence_to_claim = 0;
  Sequence last_consumed_sequence = -1;
  SequenceCounter published_cursor;
  std::vector<const SequenceCounter*> consumers;
};

}  // namespace somnia::disruptor