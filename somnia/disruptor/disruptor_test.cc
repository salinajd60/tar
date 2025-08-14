#include "consumer.h"
#include "somnia/disruptor/disruptor_ring_buffer.h"
#include "somnia/disruptor/dynamic_disruptor.h"
#include "somnia/disruptor/producer.h"
#include "somnia/lib/address.h"
#include "somnia/lib/dynamic_slab.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::disruptor;

std::size_t GetTestDisruptorRingBufferSize() {
  return std::max<std::size_t>(GetDisruptorRingBufferPageSize(), 1ull * 1024 * 1024);
}

TEST(DisruptorTest, DynamicElement) {
  using Element = std::uint64_t;

  DynamicDisruptor<Element> disruptor{GetTestDisruptorRingBufferSize()};
  DynamicProducer<Element>& producer = disruptor.GetProducer();
  DynamicConsumer<Element>& consumer = disruptor.CreateConsumer("consumer", true);

  constexpr std::size_t kNumElements = 1 * 1024 * 1024;

  std::thread producer_thread([&]() {
    PinThreadToCores({0});

    for (std::size_t i = 0; i < kNumElements; i++) {
      producer.BlockingAllocateObject([&](std::uint64_t& object, auto&) { object = i; });
    }
  });

  std::thread consumer_thread([&]() {
    PinThreadToCores({2});

    std::uint64_t i = 0;
    while (i < kNumElements) {
      consumer.BlockingDequeueObjects([&](std::uint64_t object) { RELEASE_ASSERT(object == i++); });
    }
  });

  producer_thread.join();
  consumer_thread.join();
}

TEST(DisruptorTest, DynamicElementMultipleConsumers) {
  using Element = std::uint64_t;

  DynamicDisruptor<Element> disruptor{GetTestDisruptorRingBufferSize()};
  DynamicProducer<Element>& producer = disruptor.GetProducer();

  constexpr std::size_t kNumElements = 1 * 1024 * 1024;

  std::vector<std::thread> consumer_threads;
  for (std::size_t consumer_index = 0; consumer_index < 8; consumer_index++) {
    DynamicConsumer<Element>& consumer = disruptor.CreateConsumer("consumer", false);
    consumer_threads.emplace_back([&]() {
      std::uint64_t i = 0;
      while (i < kNumElements) {
        consumer.BlockingDequeueObjects(
            [&](std::uint64_t object) { RELEASE_ASSERT(object == i++); });
      }
    });
  }

  std::thread producer_thread([&]() {
    PinThreadToCores({0});

    for (std::size_t i = 0; i < kNumElements; i++) {
      producer.BlockingAllocateObject([&](std::uint64_t& object, auto&) { object = i; });
    }
  });

  producer_thread.join();
  for (auto& consumer : consumer_threads) {
    consumer.join();
  }
}

TEST(DisruptorTest, DynamicSlab) {
  using Element = DynamicSlab<std::uint64_t>;

  DynamicDisruptor<Element> disruptor{GetTestDisruptorRingBufferSize()};
  DynamicProducer<Element>& producer = disruptor.GetProducer();
  DynamicConsumer<Element>& consumer = disruptor.CreateConsumer("consumer", true);

  constexpr std::size_t kNumValues = 1 * 1024 * 1024;

  std::thread producer_thread([&]() {
    PinThreadToCores({0});

    std::uint64_t next_value = 0;
    while (next_value < kNumValues) {
      producer.BlockingAllocateObject([&](Element& object, DisruptorSlabAllocator& allocator) {
        // Decide how many elements to allocate.
        std::size_t num_elements = 1 + next_value % 8;

        // Resize the slab array.
        object.resize(allocator, num_elements);

        // And fill the values.
        for (auto& value : object) {
          value = next_value++;
        }
      });
    }
  });

  std::thread consumer_thread([&]() {
    PinThreadToCores({2});

    std::uint64_t next_expected_value = 0;
    while (next_expected_value < kNumValues) {
      consumer.BlockingDequeueObjects([&](Span<std::uint64_t> object) {
        for (auto value : object) {
          RELEASE_ASSERT(value == next_expected_value);
          next_expected_value++;
        }
      });
    }
  });

  producer_thread.join();
  consumer_thread.join();
}

TEST(DisruptorTest, NestedDynamicSlab) {
  struct Log {
    Address account;
    DynamicSlab<std::uint8_t> data;
    DynamicSlab<uint256> topics;
  };

  struct Receipt {
    DynamicSlab<Log> logs;
  };

  DynamicDisruptor<Receipt> disruptor{GetTestDisruptorRingBufferSize()};
  DynamicProducer<Receipt>& producer = disruptor.GetProducer();
  DynamicConsumer<Receipt>& consumer = disruptor.CreateConsumer("consumer", true);

  constexpr std::size_t kNumReceipts = 16 * 1024;

  std::thread producer_thread([&]() {
    PinThreadToCores({0});

    for (std::size_t receipt_index = 0; receipt_index < kNumReceipts; receipt_index++) {
      producer.BlockingAllocateObject([&](Receipt& receipt, DisruptorSlabAllocator& allocator) {
        // Add some logs.
        receipt.logs.resize(allocator, receipt_index % 8);

        // Fill the logs.
        for (auto& log : receipt.logs) {
          log.account = AddressFromInt(receipt_index);
          log.data.assign(allocator, StringToBytes("hello" + std::to_string(receipt_index)));
          log.topics.resize(allocator, receipt_index % 4);
          for (auto& topic : log.topics) {
            topic = receipt_index;
          }
        }
      });
    }
  });

  std::thread consumer_thread([&]() {
    PinThreadToCores({2});

    std::uint64_t next_receipt_index = 0;
    while (next_receipt_index < kNumReceipts) {
      consumer.BlockingDequeueObjects([&](const Receipt& receipt) {
        std::uint64_t receipt_index = next_receipt_index++;

        RELEASE_ASSERT(receipt.logs.size() == receipt_index % 8);
        for (const auto& log : receipt.logs) {
          RELEASE_ASSERT(log.account == AddressFromInt(receipt_index));
          RELEASE_ASSERT(BytesToString(log.data) == "hello" + std::to_string(receipt_index));
          RELEASE_ASSERT(log.topics.size() == receipt_index % 4);
          for (const auto& topic : log.topics) {
            RELEASE_ASSERT(topic == receipt_index);
          }
        }
      });
    }
  });

  producer_thread.join();
  consumer_thread.join();
}

TEST(DisruptorTest, NonTrivialElement) {
  using Element = std::vector<std::uint64_t>;

  DynamicDisruptor<Element> disruptor{GetTestDisruptorRingBufferSize()};
  DynamicProducer<Element>& producer = disruptor.GetProducer();
  DynamicConsumer<Element>& consumer = disruptor.CreateConsumer("consumer", true);

  constexpr std::size_t kNumElements = 32 * 1024;

  std::thread producer_thread([&]() {
    PinThreadToCores({0});

    for (std::size_t i = 0; i < kNumElements; i++) {
      producer.BlockingAllocateObject([&](Element& object, auto&) {
        object.clear();
        for (std::size_t k = 0; k < i % 8; k++) {
          object.emplace_back(k);
        }
      });
    }
  });

  std::thread consumer_thread([&]() {
    PinThreadToCores({2});

    std::uint64_t i = 0;
    while (i < kNumElements) {
      consumer.BlockingDequeueObjects([&](Element& object) {
        RELEASE_ASSERT(object.size() == i % 8);
        for (std::size_t k = 0; k < object.size(); k++) {
          RELEASE_ASSERT(object[k] == k);
        }
        i++;
      });
    }
  });

  producer_thread.join();
  consumer_thread.join();
}

TEST(DisruptorTest, DynamicSlabResizeToRingBufferSize) {
  using Element = DynamicSlab<std::uint64_t>;

  const std::size_t ring_buffer_size = GetDisruptorRingBufferPageSize();

  DynamicDisruptor<Element> disruptor{ring_buffer_size};
  DynamicProducer<Element>& producer = disruptor.GetProducer();
  DynamicConsumer<Element>& consumer = disruptor.CreateConsumer("consumer", true);

  const std::size_t num_elements_in_ring_buffer = ring_buffer_size / sizeof(std::uint64_t);

  // Produce a slab that is exactly the size of the ring buffer, this should fallback to the malloc
  // allocator as the frame header would have already been allocated reducing the available space.
  producer.BlockingAllocateObject([&](Element& element, DisruptorSlabAllocator& allocator) {
    element.resize(allocator, num_elements_in_ring_buffer);
  });

  // Consume the slab and verify that it's the correct size.
  consumer.BlockingDequeueObjects(
      [&](Element& element) { RELEASE_ASSERT(element.size() == num_elements_in_ring_buffer); });
}

TEST(DisruptorTest, DynamicSlabMallocFallbackAllocations) {
  using Element = DynamicSlab<std::uint64_t>;

  const std::size_t ring_buffer_size = GetDisruptorRingBufferPageSize();

  DynamicDisruptor<Element> disruptor{ring_buffer_size};
  DynamicProducer<Element>& producer = disruptor.GetProducer();
  DynamicConsumer<Element>& consumer = disruptor.CreateConsumer("consumer", true);

  // Create slabs that are larger than the ring buffer size to force malloc fallback
  const std::size_t slab_size = ring_buffer_size / sizeof(std::uint64_t) * 2;
  const std::size_t kNumSlabs = 4;

  std::atomic<std::size_t> slabs_produced{0};
  std::atomic<std::size_t> slabs_consumed{0};

  // Producer thread that will create slabs larger than the ring buffer
  std::thread producer_thread([&]() {
    PinThreadToCores({0});

    for (std::size_t i = 0; i < kNumSlabs; i++) {
      producer.BlockingAllocateObject([&](Element& element, DisruptorSlabAllocator& allocator) {
        // This resize should trigger malloc fallback since the slab is larger than ring buffer
        element.resize(allocator, slab_size);

        // Fill with unique values to verify data integrity
        for (std::size_t j = 0; j < slab_size; j++) {
          element[j] = i * slab_size + j;
        }
        slabs_produced++;
      });
    }
  });

  // Consumer thread that verifies the data
  std::thread consumer_thread([&]() {
    PinThreadToCores({1});

    while (slabs_consumed < kNumSlabs) {
      consumer.BlockingDequeueObjects([&](Element& element) {
        // Verify the slab size and contents
        RELEASE_ASSERT(element.size() == slab_size);
        for (std::size_t j = 0; j < slab_size; j++) {
          RELEASE_ASSERT(element[j] == slabs_consumed * slab_size + j);
        }
        slabs_consumed++;
      });
    }
  });

  producer_thread.join();
  consumer_thread.join();

  // Verify that all slabs were produced and consumed
  RELEASE_ASSERT(slabs_produced == kNumSlabs);
  RELEASE_ASSERT(slabs_consumed == kNumSlabs);
}