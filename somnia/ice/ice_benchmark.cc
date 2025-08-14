// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "ice_modifier.h"
#include "somnia/ice/ice.h"
#include "somnia/ice/ice_implementation.h"
#include "somnia/ice/immutable_block.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/storage/storage_database.h"
#include "somnia/test/common.h"

#include <benchmark/benchmark.h>
#include <unistd.h>
#include <random>
#include <unordered_map>

using namespace somnia;
using namespace somnia::ice;

struct IceBenchmark {
  using Key = uint256;
  using Value = uint256;

  IceBenchmark(IceParameters parameters, std::size_t num_keys) : database{parameters} {
    for (std::size_t i = 0; i < num_keys; i++) {
      **modifier.CreateValue(i) = i;
      database.Tick(storage_database, i * 1000, HashFromInt(i));
    }
  }

  std::string data_directory = NewTestWorkDir("ice_benchmark");
  IceParameters parameters;
  StorageDatabase storage_database{data_directory, {}};
  IceDb<Key, Value> database;
  IceModifier<Key, Value> modifier{database};
};

IMPLEMENT_ICE_DB(IceBenchmark::Key, IceBenchmark::Value)

static void IceBenchmarkInCacheGet(benchmark::State& state) {
  IceParameters parameters;
  std::size_t num_keys = 1024 * 1024;
  parameters.protocol_parameters.initial_in_memory_cache_size_elements = num_keys * 2;
  IceBenchmark benchmark{parameters, num_keys};

  std::array<std::size_t, 2> next_keys = {};
  for (auto _ : state) {
    for (auto& next_key : next_keys) {
      auto response = *benchmark.modifier.GetReference(next_key);
      benchmark::DoNotOptimize(response);
      RELEASE_ASSERT(response);

      next_key = (next_key + 1 + (response->To64BitUnsafe() % 2)) % num_keys;
    }
  }
}
BENCHMARK(IceBenchmarkInCacheGet)->Unit(benchmark::TimeUnit::kNanosecond);

static void IceBenchmarkOutOfCacheGet(benchmark::State& state) {
  IceParameters parameters;
  std::size_t num_keys = 1024 * 1024;
  parameters.protocol_parameters.initial_in_memory_cache_size_elements = 16;
  IceBenchmark benchmark{parameters, num_keys};

  std::size_t next_key = 0;
  for (auto _ : state) {
    auto response = benchmark.modifier.GetReference(next_key);
    benchmark::DoNotOptimize(response);

    next_key = (next_key + 1) % num_keys;
  }
}
BENCHMARK(IceBenchmarkOutOfCacheGet)->Unit(benchmark::TimeUnit::kNanosecond)->Iterations(5000);

static void IceBenchmarkSnapshot(benchmark::State& state) {
  IceParameters parameters;
  std::size_t num_keys = 8ull * 1024 * 1024;
  parameters.protocol_parameters.initial_in_memory_cache_size_elements = 16ull * 1024 * 1024;
  IceBenchmark benchmark{parameters, num_keys};

  // Create a warmup snapshot.
  benchmark.database.TakeBlockingSnapshot(benchmark.storage_database);

  // Then take a snapshot. This just measures the snapshot overhead as we are not changing any keys
  // (and so no slots will be rehashed).
  for (auto _ : state) {
    [&] NO_INLINE {
      auto snapshot = benchmark.database.TakeBlockingSnapshot(benchmark.storage_database);
      benchmark::DoNotOptimize(snapshot);
    }();
  }
}
BENCHMARK(IceBenchmarkSnapshot)->Unit(benchmark::TimeUnit::kMillisecond)->Iterations(1000);

static void IceBenchmarkBlockMerge(benchmark::State& state) {
  IceParameters parameters;
  IceVersionedParameters versioned_parameters;
  IceBenchmark benchmark{parameters, 0};

  // Create 4 immutable blocks, each with powers of two numbers of values.
  std::vector<internal::ImmutableBlock> immutable_blocks;
  for (std::size_t block_index = 0; block_index < 4; block_index++) {
    std::uint64_t num_values = 256 * 1024 * (1 << block_index);
    IceOrderedMap<IceBenchmark::Key, IceBenchmark::Value> values;
    for (std::size_t i = 0; i < num_values; i++) {
      values[i] = i;
    }

    immutable_blocks.emplace_back(
        internal::ImmutableBlockMerger<IceBenchmark::Key, IceBenchmark::Value>::MergeBlocks(
            parameters, versioned_parameters, benchmark.storage_database, values, {},
            HashFromInt(block_index)));
  }

  // Then collect the data for the benchmark merge.
  std::vector<const internal::ImmutableBlock*> blocks_to_merge;
  for (const auto& block : immutable_blocks) {
    blocks_to_merge.emplace_back(&block);
  }

  IceOrderedMap<IceBenchmark::Key, IceBenchmark::Value> values;
  for (std::size_t i = 0; i < 256 * 1024; i++) {
    values[i] = i;
  }

  for (auto _ : state) {
    [&] NO_INLINE {
      // Merge the blocks.
      auto block =
          internal::ImmutableBlockMerger<IceBenchmark::Key, IceBenchmark::Value>::MergeBlocks(
              parameters, versioned_parameters, benchmark.storage_database, values, blocks_to_merge,
              ZeroHash());
    }();
  }

  // Then delete the temporaries directory to avoid inflating the disk.
  DeleteFileOrDirectory(fmt::format("{}/temporaries", benchmark.data_directory));
}
BENCHMARK(IceBenchmarkBlockMerge)->Unit(benchmark::TimeUnit::kMillisecond)->Iterations(1);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}