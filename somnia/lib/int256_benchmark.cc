// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

#include <benchmark/benchmark.h>

using namespace somnia;

static void BigDivBenchmark(benchmark::State& state) {
  uint256 start_value =
      uint256::FromHexString("0x00000000000000000000001ab617f455f4189cf9bf433a5294fdddfcef0f4af3");
  uint256 divisor_value =
      uint256::FromHexString("0x000000000000000000000000000000000000000000000000000000000000236e");

  // Make the values dynamic.
  start_value += RandomInteger(0, 1);
  divisor_value += RandomInteger(0, 1);

  uint256 current_value = start_value;
  for (auto _ : state) {
    uint256 result = current_value / divisor_value;
    current_value += (result & 1);
  }
  benchmark::DoNotOptimize(current_value);
}
BENCHMARK(BigDivBenchmark)->Unit(benchmark::TimeUnit::kNanosecond);

static void BigSignedDivBenchmark(benchmark::State& state) {
  int256 start_value = -static_cast<int256>(
      uint256::FromHexString("0x00000000000000000000001ab617f455f4189cf9bf433a5294fdddfcef0f4af3"));
  int256 divisor_value = static_cast<int256>(
      uint256::FromHexString("0x000000000000000000000000000000000000000000000000000000000000236e"));

  // Make the values dynamic.
  start_value += RandomInteger(0, 1);
  divisor_value += RandomInteger(0, 1);

  int256 current_value = start_value;
  for (auto _ : state) {
    int256 result = current_value / divisor_value;
    current_value += (result & 1);
  }
  benchmark::DoNotOptimize(current_value);
}
BENCHMARK(BigSignedDivBenchmark)->Unit(benchmark::TimeUnit::kNanosecond);

static void SmallDivBenchmark(benchmark::State& state) {
  uint256 start_value = 1000;
  uint256 divisor_value = 10;

  // Make the values dynamic.
  start_value += RandomInteger(0, 1);
  divisor_value += RandomInteger(0, 1);

  uint256 current_value = start_value;
  for (auto _ : state) {
    uint256 result = current_value / divisor_value;
    current_value += (result & 1);
  }
  benchmark::DoNotOptimize(current_value);
}
BENCHMARK(SmallDivBenchmark)->Unit(benchmark::TimeUnit::kNanosecond);

static void AddModBenchmark(benchmark::State& state) {
  uint256 a =
      uint256::FromHexString("0x000000000000000040c9d539c335dd0653b1c184000000000000000000000000");
  uint256 b =
      uint256::FromHexString("0x00000000000000000000000000000000000000000146d88a3a2ce111752122fc");
  uint256 n =
      uint256::FromHexString("0x0000000000000000000000000000000000000000ffffffffc981127cbac3f6af");

  uint256 current_value = a;
  for (auto _ : state) {
    uint256 result = Uint256AddMod(a, b, n);
    current_value += (result & 1);
  }
  benchmark::DoNotOptimize(current_value);
}
BENCHMARK(AddModBenchmark)->Unit(benchmark::TimeUnit::kNanosecond);

static void MulModBenchmark(benchmark::State& state) {
  uint256 a =
      uint256::FromHexString("0x000000000000000040c9d539c335dd0653b1c184000000000000000000000000");
  uint256 b =
      uint256::FromHexString("0x00000000000000000000000000000000000000000146d88a3a2ce111752122fc");
  uint256 n =
      uint256::FromHexString("0x0000000000000000000000000000000000000000ffffffffc981127cbac3f6af");

  uint256 current_value = a;
  for (auto _ : state) {
    uint256 result = Uint256MulMod(a, b, n);
    current_value += (result & 1);
  }
  benchmark::DoNotOptimize(current_value);
}
BENCHMARK(MulModBenchmark)->Unit(benchmark::TimeUnit::kNanosecond);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}