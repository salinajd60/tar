// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "consumer.h"
#include "somnia/disruptor/disruptor_ring_buffer.h"
#include "somnia/disruptor/producer.h"
#include <benchmark/benchmark.h>
#include <random>

using namespace somnia;
using namespace somnia::disruptor;

static void DisruptorBenchmark(benchmark::State& state) {
  std::uint64_t capacity = 1024 * 1024;
  DisruptorRingBuffer<std::uint64_t> ring_buffer{capacity};
  constexpr std::size_t kRequiredElementsConsumed = 50ull * 1024 * 1024;

  for (auto _ : state) {
    Producer producer{capacity};
    Consumer consumer{producer.GetPublishedCursor()};
    producer.AddConsumer(consumer);

    // Run a thread to publish up to `kRequiredElementsConsumed`, one at a time.
    std::thread producer_thread([&]() {
      PinThreadToCores({0});

      std::uint64_t num_published = 0;
      while (num_published < kRequiredElementsConsumed) {
        producer.BlockingPublish(1, [&](Sequence from) {
          ring_buffer[from] = num_published;
          num_published += 1;
        });
      }
    });

    // Run a thread to consume up to `kRequiredElementsConsumed`.
    std::thread consumer_thread([&]() {
      PinThreadToCores({2});

      std::uint64_t last_value_published = 0;
      while (last_value_published + 1 < kRequiredElementsConsumed) {
        auto [from, count] = *consumer.BlockingWaitForNextElement();
        last_value_published = ring_buffer[from + count - 1];
        consumer.MarkAsConsumed(from + count - 1);
      }
    });

    // And wait for both to finish.
    producer_thread.join();
    consumer_thread.join();
  }
}
BENCHMARK(DisruptorBenchmark)->Iterations(4);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}