// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "sha256.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/keccak.h"
#include "somnia/lib/wyhash.h"
#include <benchmark/benchmark.h>
#include <unistd.h>
#include <random>
#include <unordered_map>

using namespace somnia;

static void BlakeBenchmark(benchmark::State& state) {
  std::vector<std::uint8_t> data;
  data.resize(state.range(0));
  GenerateRandomBytes(data);

  for (auto _ : state) {
    data[0]++;
    Hash result = BLAKE3::HashData(data);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(BlakeBenchmark)
    ->Unit(benchmark::TimeUnit::kNanosecond)
    ->RangeMultiplier(2)
    ->Range(2, 1024 * 1024);

static void Keccak256Benchmark(benchmark::State& state) {
  std::vector<std::uint8_t> data;
  data.resize(state.range(0));
  GenerateRandomBytes(data);

  for (auto _ : state) {
    data[0]++;
    Hash result = Keccak256::HashData(data);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(Keccak256Benchmark)
    ->Unit(benchmark::TimeUnit::kNanosecond)
    ->RangeMultiplier(2)
    ->Range(2, 1024 * 1024);

static void Sha256Benchmark(benchmark::State& state) {
  std::vector<std::uint8_t> data;
  data.resize(state.range(0));
  GenerateRandomBytes(data);

  for (auto _ : state) {
    data[0]++;
    Hash result = Sha256::HashData(data);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(Sha256Benchmark)
    ->Unit(benchmark::TimeUnit::kNanosecond)
    ->RangeMultiplier(2)
    ->Range(2, 1024 * 1024);

static void WyhashBenchmark(benchmark::State& state) {
  std::array<std::uint8_t, 32> data;
  GenerateRandomBytes(data);
  auto salt = wyhash::make_salt(RandomInteger<std::uint64_t>());
  for (auto _ : state) {
    data[0]++;
    //     auto result = wyhash::make_salt(seed++);
    auto result = wyhash::hash(data.data(), data.size(), salt);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(WyhashBenchmark)->Unit(benchmark::TimeUnit::kNanosecond);

static void WyhashFastArrayBenchmark(benchmark::State& state) {
  std::array<std::uint64_t, 4> data;
  GenerateRandomBytes(ByteSpan(reinterpret_cast<std::uint8_t*>(&data), sizeof(data)));
  auto salt = wyhash::make_salt(RandomInteger<std::uint64_t>());
  for (auto _ : state) {
    data[0]++;
    auto result = wyhash::FastHashComponents(data[0], data[1], data[2], data[3], salt);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(WyhashFastArrayBenchmark)->Unit(benchmark::TimeUnit::kNanosecond);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}