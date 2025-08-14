// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "somnia/contracts/contract_loader.h"
#include "somnia/lib/ops.h"

#include <benchmark/benchmark.h>

using namespace somnia;

static void JumpdestBenchmmark(benchmark::State& state) {
  std::vector<std::uint8_t> bytecode = ContractLoader::LoadContract("TestToken").GetRuntimeCode();
  Bitset result;
  for (auto _ : state) {
    CalculateValidJumpDestinationsForBytecode(bytecode, result);
  }
  benchmark::DoNotOptimize(result.IsSet(bytecode[0]));
}
BENCHMARK(JumpdestBenchmmark)->Unit(benchmark::TimeUnit::kNanosecond);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}