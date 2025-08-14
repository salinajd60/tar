// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "somnia/parameters/parameters.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/state/contract_storage.impl.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"

#include <benchmark/benchmark.h>
#include <random>

using namespace somnia;

struct ContractStorageBenchmark {
  static constexpr std::size_t kNumKeys = 1 * 256;

  ContractStorageBenchmark() {
    // Create a random (non inlinable) contract account ID.
    contract_account_id = RandomInteger<std::uint16_t>();

    // Add all accounts as 64-byte Solidity style mapping inputs.
    solidity_mapping_index = RandomInteger<std::uint8_t>();
    for (std::size_t i = 0; i < kNumKeys; i++) {
      auto key = GenerateSolidityKey(NonRandomAddress(i));

      auto storage_key =
          ContractStorage::ContractKey::TypeBWithMatchingPayloadKey(contract_account_id, key);
      auto handle = world_state_modifier.contract_storage_state.CreateValue(storage_key);
      (*handle)->value = 1;
    }

    spdlog::info("Finished setup");
  }

  void Benchmark(benchmark::State& state) {
    // Create some solidity keys.
    std::vector<std::array<std::uint8_t, 64>> solidity_keys;
    for (std::size_t i = 0; i < kNumKeys; i++) {
      solidity_keys.emplace_back(GenerateSolidityKey(NonRandomAddress(i)));
    }

    std::size_t next_key_index = 0;
    for (auto _ : state) {
      // Reset the modifier.
      world_state_modifier.contract_storage_state.Reset(false);

      // Get the Solidity key.
      const auto& solidity_key = solidity_keys[next_key_index];

      [&] NO_INLINE {
        // And fetch the key.
        uint256 value = EXPECT(ContractStorage::ReadHashedKey(
            chain_parameters.protocol_parameters.GetLatestVersionedParameters(), solidity_key,
            contract_account_id, world_state_modifier));
        benchmark::DoNotOptimize(value);

        next_key_index = (next_key_index + value.To64BitUnsafe()) % kNumKeys;
      }();
    }
  }

  std::array<std::uint8_t, 64> GenerateSolidityKey(const Address& address) {
    // The solidity key is the 20 byte address and then the mapping index.
    std::array<std::uint8_t, 64> key = {};
    key[63] = solidity_mapping_index;
    static_assert(sizeof(address) == 20);
    memcpy(&key[12], address.data(), sizeof(address));
    return key;
  }

private:
  ChainParameters chain_parameters = [] {
    ChainParameters parameters;
    ChainParametersLoader::ApplyTestnetChainParameters(parameters);
    parameters.protocol_parameters.world_state_protocol_parameters.contract_storage_parameters
        .initial_in_memory_cache_size_elements = kNumKeys * 2;
    parameters.protocol_parameters.ForEachVersionedParameters(
        [](VersionedProtocolParameters& parameters) {
          parameters.contract_storage_cache_size = kNumKeys * 2;
        });
    return parameters;
  }();
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  AccountId contract_account_id;
  std::uint8_t solidity_mapping_index;
};

static void GetHashedKeyBenchmark(benchmark::State& state) {
  ContractStorageBenchmark benchmark;
  benchmark.Benchmark(state);
}
BENCHMARK(GetHashedKeyBenchmark)->Unit(benchmark::TimeUnit::kNanosecond)->Iterations(20000000ull);
BENCHMARK(GetHashedKeyBenchmark)->Unit(benchmark::TimeUnit::kNanosecond)->Iterations(1ull << 50);

// We also include a benchmark which is a raw cold RAM pointer lookup chain. This is the baseline
// for a single RAM read.
static void RamLoop(benchmark::State& state) {
  static constexpr std::size_t kNumElements = 2ull * 1024 * 1024 * 1024 / sizeof(std::uint64_t);
  std::vector<std::uint64_t> data;
  data.resize(kNumElements);
  for (std::size_t i = 0; i < kNumElements; i++) {
    data[i] = i;
  }

  std::mt19937 generator{0};
  std::shuffle(data.begin(), data.end(), generator);

  std::size_t next_index = 0;
  for (auto _ : state) {
    std::uint64_t value = data[next_index];
    benchmark::DoNotOptimize(value);
    next_index = value;
  }
}
BENCHMARK(RamLoop)->Unit(benchmark::TimeUnit::kNanosecond)->Iterations(20000000ull);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}