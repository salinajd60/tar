#pragma once

#include "somnia/lib/common.h"

namespace somnia::disruptor {

using Sequence = std::int64_t;

struct alignas(64) SequenceCounter {
  Sequence GetSequence() const {
    return sequence.load(std::memory_order::acquire);
  }

  void SetSequence(Sequence new_sequence) {
    sequence.store(new_sequence, std::memory_order::release);
  }

  static Sequence GetMinimumCounter(Span<const SequenceCounter* const> sequence_counters) {
    DEBUG_ASSERT(sequence_counters.size() > 0);
    Sequence sequence = std::numeric_limits<Sequence>::max();
    for (const SequenceCounter* counter : sequence_counters) {
      sequence = std::min(sequence, counter->GetSequence());
    }
    return sequence;
  }

private:
  std::atomic<Sequence> sequence = -1;
  MAYBE_UNUSED std::array<std::uint8_t, 64 - sizeof(Sequence)> padding;
};

}  // namespace somnia::disruptor