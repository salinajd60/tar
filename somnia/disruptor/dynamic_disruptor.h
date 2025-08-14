#pragma once

#include "somnia/disruptor/consumer.h"
#include "somnia/disruptor/disruptor_ring_buffer.h"
#include "somnia/disruptor/producer.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/metrics.h"
#include "somnia/lib/optional.h"
#include "somnia/lib/result.h"

// A "dynamic disruptor" is a disruptor which can hold an arbitrary user type, but can also allocate
// dynamically sized data straight onto the disruptor. For example, we could publish a
// DynamicSpan<int>, and the allocated integers will be placed on the disruptor's ring buffer, and
// trivially freed when they are consumed.
//
// We implement this via a disruptor of bytes, and then the producer pushes "frames", with a size
// header, that contain the user type along with any data allocated using the
// `DisruptorSlabAllocator` which the producer was given.
namespace somnia::disruptor {

// When publishing an element onto a dynamic disruptor, the DynamicProducer gives the user a
// `DisruptorSlabAllocator`, which can be used to allocate data onto the disruptor. The main use
// case is with `DynamicSpan`s.
struct DisruptorSlabAllocator {
  DisruptorSlabAllocator(Producer& producer, DisruptorRingBuffer<std::uint8_t>& ring_buffer)
  : producer{producer}, ring_buffer{ring_buffer} {
    // Remember the sequence where this frame started.
    start_sequence = producer.GetNextSequenceToClaim();

    // And see how many bytes we know we can publish, without actually checking the consumers.
    std::size_t num_bytes_we_can_definitely_publish = producer.GetNumKnownPublishableElements();

    // We can therefore initialise the slab allocator to this range.
    SetAllocatedRegion(ByteSpan(&ring_buffer[start_sequence], num_bytes_we_can_definitely_publish));
  }

  ~DisruptorSlabAllocator() {
    // When the slab allocator gets destructed, we claim and commit the bytes that we ended up
    // allocating.
    Sequence claimed_sequence = producer.BlockingClaim(GetNumUsedBytes());
    DEBUG_ASSERT(claimed_sequence == start_sequence);
    ALLOW_UNUSED(claimed_sequence);
    producer.Commit(start_sequence, GetNumUsedBytes());
  }

  NON_COPYABLE_OR_MOVABLE(DisruptorSlabAllocator);

  // Returns an error if the allocation is not possible.
  template <typename T>
  Result<T*> TryAllocateUninitialised(std::size_t num_elements) {
    return static_cast<T*>(TRY(AllocateUninitialisedBytes<alignof(T)>(num_elements * sizeof(T))));
  }

  template <typename T>
  std::function<void(T*, std::size_t)> GetFreeFunction() {
    return nullptr;
  }

  std::uint64_t GetNumUsedBytes() const {
    return next_free_byte - base_pointer;
  }

  template <std::size_t Alignment>
  static std::uint8_t* AlignUpPointer(std::uint8_t* unaligned_pointer) {
    // Round up to the nearest alignment.
    std::uintptr_t pointer = reinterpret_cast<std::uintptr_t>(unaligned_pointer);
    pointer = Alignment * ((pointer + Alignment - 1) / Alignment);
    return reinterpret_cast<std::uint8_t*>(pointer);
  }

private:
  Producer& producer;
  DisruptorRingBuffer<std::uint8_t>& ring_buffer;
  Sequence start_sequence;

  std::uint8_t* base_pointer = nullptr;
  std::uint8_t* allocated_end = nullptr;
  std::uint8_t* next_free_byte = nullptr;

  template <std::size_t Alignment>
  Result<void*> AllocateUninitialisedBytes(size_t num_bytes) {
    // Find the pointer by aligning up our next free pointer.
    std::uint8_t* pointer = AlignUpPointer<Alignment>(next_free_byte);

    if (UNLIKELY(pointer + num_bytes > allocated_end)) {
      // Try to grow the allocation to at least the size that we need.
      ByteSpan new_allocated_region = TRY(GrowAllocation(pointer + num_bytes - base_pointer));
      SetAllocatedRegion(new_allocated_region);
    }

    // And bump the next free byte to after this allocation.
    next_free_byte = pointer + num_bytes;
    return pointer;
  }

  void SetAllocatedRegion(ByteSpan new_allocated_region) {
    std::uint64_t current_used_bytes = GetNumUsedBytes();
    DEBUG_ASSERT(current_used_bytes <= new_allocated_region.size());
    base_pointer = new_allocated_region.data();
    allocated_end = base_pointer + new_allocated_region.size();
    next_free_byte = base_pointer + current_used_bytes;
  }

  Result<ByteSpan> GrowAllocation(std::uint64_t required_bytes) {
    // The slab allocator needs more space.
    std::uint64_t frame_bytes = GetNumUsedBytes() + required_bytes;

    if (UNLIKELY(frame_bytes > ring_buffer.GetCapacity())) {
      // It's not possible to grow the allocation beyond the ring buffer capacity, so just fail.
      return ResultError();
    }

    // Try growing the allocation by a factor of 2, but not beyond the ring buffer capacity.
    std::uint64_t num_bytes_to_allocate = std::min(frame_bytes * 2, ring_buffer.GetCapacity());

    // Then wait for the last sequence number to be publishable.
    Sequence sequence_number_we_need_to_be_free =
        start_sequence + static_cast<std::int64_t>(num_bytes_to_allocate) - 1;
    producer.WaitForSequenceNumberToBePublishable(sequence_number_we_need_to_be_free);

    // We can grow the allocation.
    return ByteSpan(&ring_buffer[start_sequence], num_bytes_to_allocate);
  }
};

// This allocates a ring buffer that the disruptor slab allocator can then use. This can be used to
// test classes which require a slab allocator.
struct TestDisruptorSlabAllocator {
  TestDisruptorSlabAllocator(std::size_t max_capacity = 1ull * 1024 * 1024 * 1024)
  : disruptor_ring_buffer{max_capacity} {}

  DisruptorSlabAllocator& operator*() {
    return disruptor_allocator;
  }

  void Reset() {
    // Consume everything which has been published, so the publisher can allocate the full ring
    // buffer again.
    disruptor_consumer.MarkAsConsumed(disruptor_producer.GetPublishedCursor().GetSequence());
  }

private:
  DisruptorRingBuffer<std::uint8_t> disruptor_ring_buffer;
  Producer disruptor_producer{disruptor_ring_buffer.GetCapacity()};
  Consumer disruptor_consumer{disruptor_producer.GetPublishedCursor()};
  DisruptorSlabAllocator disruptor_allocator{disruptor_producer, disruptor_ring_buffer};
};

template <typename T>
struct DynamicProducer {
  template <typename Func>
  void BlockingAllocateObject(Func&& func) {
    static_assert(std::is_invocable_v<Func, T&, DisruptorSlabAllocator&>);

    // We want to add another object onto the disruptor, but the user wants to allocate dynamic data
    // along with that object.
    //
    // To support this, we construct a `DisruptorSlabAllocator`, which is able to allocate directly
    // onto the disruptor, in space that we know is free to publish to.
    DisruptorSlabAllocator disruptor_slab_allocator{producer, ring_buffer};

    // First allocate a frame header, which we will end up writing the number of allocated bytes.
    std::uint64_t* frame_header =
        EXPECT_DEBUG(disruptor_slab_allocator.TryAllocateUninitialised<std::uint64_t>(1));

    // Then allocate an instance of the object. We allow a non-trivial destructor, as we destruct
    // the object in the consumer handler.
    T* object = EXPECT_DEBUG(disruptor_slab_allocator.TryAllocateUninitialised<T>(1));

    // Construct the object.
    new (object) T;

    // Then call the handler, with the object and the allocator.
    func(*object, disruptor_slab_allocator);

    // Then write the number of allocated bytes into the frame header.
    *frame_header = disruptor_slab_allocator.GetNumUsedBytes();

    // When the slab allocator destructs, it will commit this object.
  }

  void BlockingQueueObject(T&& object) {
    BlockingAllocateObject(
        [&](T& in_place_object, DisruptorSlabAllocator&) { in_place_object = std::move(object); });
  }

private:
  template <typename K>
  friend struct DynamicConsumer;
  template <typename K>
  friend struct DynamicDisruptor;

  DisruptorRingBuffer<std::uint8_t>& ring_buffer;
  Producer producer;

  DynamicProducer(DisruptorRingBuffer<std::uint8_t>& ring_buffer)
  : ring_buffer{ring_buffer}, producer{ring_buffer.GetCapacity()} {}
};

template <typename T>
struct DynamicConsumer {
  template <typename ObjectHandler>
  void BlockingDequeueObjects(ObjectHandler&& func,
                              Optional<MonotonicClock::duration> timeout = std::nullopt) {
    BlockingDequeueObjects(std::forward<ObjectHandler>(func), timeout,
                           [] { std::this_thread::sleep_for(std::chrono::microseconds(50)); });
  }

  template <typename ObjectHandler, typename YieldFunc>
  void BlockingDequeueObjects(ObjectHandler&& func, Optional<MonotonicClock::duration> timeout,
                              YieldFunc&& yield) {
    // Wait for some more bytes to consume.
    Optional<std::pair<Sequence, std::uint64_t>> more_data =
        consumer.BlockingWaitForNextElement(timeout, std::forward<YieldFunc>(yield));
    if (!more_data) {
      // This consumer has stopped or the wait timed out. Exit without calling the handler.
      return;
    }

    // We have some more data. Consume all of the frames from this data. This will mark the frames
    // as consumed.
    consume_time_metric.Increment(
        TimeCycles([&] { ConsumeFrames(more_data->first, more_data->second, func); }));
  }

  template <typename ObjectHandler>
  void BlockingDequeueSingleObject(ObjectHandler&& func) {
    // Wait for some more bytes to consume.
    Optional<std::pair<Sequence, std::uint64_t>> more_data = consumer.BlockingWaitForNextElement();
    if (!more_data) {
      // This consumer has stopped. Exit without calling the handler.
      return;
    }

    // We have some more data. Consume a single frame from this data. This will mark only the single
    // frame as consumed.
    consume_time_metric.Increment(TimeCycles([&] { ConsumeFrame(more_data->first, func); }));
  }

  void Stop() {
    consumer.Stop();
  }

  void AddDependency(DynamicConsumer& dependent_consumer) {
    consumer.AddDependency(dependent_consumer.consumer);
  }

  std::uint64_t GetNumConsumableBytes() const {
    return consumer.GetNumConsumableItems();
  }

  ~DynamicConsumer() {
    // We must have flushed our remaining data before destroying this object, else we may have
    // left dangling objects in the disruptor.
    RELEASE_ASSERT(has_drained_data);
  }

private:
  template <typename K>
  friend struct DynamicDisruptor;

  DisruptorRingBuffer<std::uint8_t>& ring_buffer;
  DynamicProducer<T>& producer;
  Consumer consumer;
  bool is_final_consumer;
  bool has_drained_data = false;
  ThreadUnsafeCounterMetric<std::uint64_t> consume_time_metric;

  DynamicConsumer(const std::string& name, DisruptorRingBuffer<std::uint8_t>& ring_buffer,
                  DynamicProducer<T>& producer, bool is_final_consumer)
  : ring_buffer{ring_buffer}
  , producer{producer}
  , consumer{producer.producer.GetPublishedCursor()}
  , is_final_consumer{is_final_consumer}
  , consume_time_metric{"dynamic_consumer_time_cycles", {{"name", name}}} {}

  template <typename ObjectHandler>
  std::uint64_t ConsumeFrame(Sequence start_sequence, ObjectHandler&& func) {
    // The DynamicProducer has queued "frames" onto the disruptor, each one starting with an
    // (aligned) 64-bit header to say the size of the frame in bytes, followed by the (aligned)
    // object.
    //
    // Pull out the size of the frame in bytes.
    std::uint64_t* frame_size_bytes_pointer = reinterpret_cast<std::uint64_t*>(
        DisruptorSlabAllocator::AlignUpPointer<alignof(std::uint64_t)>(
            &ring_buffer[start_sequence]));

    // Dereference the frame size before consuming the frame.
    std::uint64_t frame_size_bytes = *frame_size_bytes_pointer;

    // Then get a reference to the actual object, which comes after the number of bytes.
    T& object = *reinterpret_cast<T*>(DisruptorSlabAllocator::AlignUpPointer<alignof(T)>(
        reinterpret_cast<std::uint8_t*>(frame_size_bytes_pointer) + sizeof(std::uint64_t)));

    // Call the dequeue handler with this object.
    func(object);

    if (is_final_consumer) {
      // We are the final consumer. Destruct the object.
      object.~T();
    }

    // And mark that we have now consumed the final byte in this frame.
    consumer.MarkAsConsumed(start_sequence + frame_size_bytes - 1);

    return frame_size_bytes;
  }

  template <typename ObjectHandler>
  void ConsumeFrames(Sequence start_sequence, std::uint64_t num_bytes, ObjectHandler&& func) {
    // The producer is also guaranteed to only push a whole number of frames. Work through each of
    // the available frames.
    Sequence current_sequence = start_sequence;
    while (current_sequence < start_sequence + num_bytes) {
      std::uint64_t frame_size_bytes = ConsumeFrame(current_sequence, func);

      // We must have at least this number of bytes remaining.
      DEBUG_ASSERT(current_sequence + frame_size_bytes <= start_sequence + num_bytes);

      // And move to the next frame.
      current_sequence += frame_size_bytes;
    }
  }

  void DrainRemainingData() {
    RELEASE_ASSERT(!has_drained_data);
    // Before we destruct, we need to consume all available objects in the queue, so that they are
    // destroyed. It is a requirement, enforced in the `DynamicDisruptor` destructor, that the
    // producer and ring buffer are both still valid, and that the producer has stopped producing
    // items (so that we can destruct them).
    while (consumer.GetConsumedSequenceCounter().GetSequence() <
           producer.producer.GetPublishedCursor().GetSequence()) {
      BlockingDequeueObjects([](T&) {});
    }
    has_drained_data = true;
  }
};

template <typename T>
struct DynamicDisruptor {
  using Producer = DynamicProducer<T>;
  using Consumer = DynamicConsumer<T>;

  DynamicDisruptor(std::uint64_t capacity_bytes) : ring_buffer{capacity_bytes} {}

  ~DynamicDisruptor() {
    // Drain and destroy the consumers while the producer and ring buffer are still alive.
    // Drain the any remaining data on the consumer in forward order, so consumers are not blocked
    // on its dependencies to consume their remaining frames.
    for (auto& consumer : consumers) {
      consumer->DrainRemainingData();
    }
    // And pop them in reverse order to avoid dependency issues during destruction.
    while (!consumers.empty()) {
      consumers.pop_back();
    }
  }

  NON_COPYABLE_OR_MOVABLE(DynamicDisruptor);

  Producer& GetProducer() {
    return producer;
  }

  Consumer& CreateConsumer(const std::string& name, bool is_final_consumer) {
    Consumer& consumer =
        *consumers.emplace_back(new Consumer(name, ring_buffer, producer, is_final_consumer));
    producer.producer.AddConsumer(consumer.consumer);
    return consumer;
  }

  void StopConsumers() {
    for (auto& consumer : consumers) {
      consumer->Stop();
    }
  }

  std::uint64_t GetNumUsedBytesInRingBuffer() const {
    return ring_buffer.GetCapacity() - producer.producer.GetTruePublishableElements();
  }

private:
  DisruptorRingBuffer<std::uint8_t> ring_buffer;
  Producer producer{ring_buffer};
  std::vector<std::unique_ptr<Consumer>> consumers;
};

}  // namespace somnia::disruptor