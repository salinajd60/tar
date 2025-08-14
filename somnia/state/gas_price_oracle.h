#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include "somnia/lib/ring_buffer.h"
#include "somnia/parameters/parameters.h"
#include "somnia/storage/storage_database.h"
#include <shared_mutex>

namespace somnia {

// This oracle stores the latest execution gas price into the chain state.
struct GasPriceOracle final {
  struct Snapshot {
    // The current gas price which has been set from the node committee contract. This defaults to
    // the default versioned parameters base fee to be used in tests, but real execution always sets
    // this before it is read.
    uint256 current_gas_price = VersionedProtocolParameters{}.base_execution_gas_price;

    auto CollectProperties() const {
      return smash::Properties(current_gas_price);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(output, "Snapshot(current_gas_price {})", current_gas_price);
    }
  };

  // Represents a "reasonable" maximum gas price limit for transactions.
  static constexpr uint256 kMaxishGasPrice = NanoSomi(100'000);

  // Updates the oracle with the gas price for the next block to be executed. This is loaded from
  // the node committee contract.
  void SetGasPriceForNextBlock(uint256 gas_price);

  // Returns the current gas price based on average gas used
  // within the rolling window.
  const uint256& ExecutionGasPrice() const;

  // Returns either the value in the optional
  // or if the optional is empty, the base execution gas price stored within
  // GetLatestVersionedParameters.
  static uint256 GetGasPrice(const Optional<uint256>& gas_price,
                             const VersionedProtocolParameters& parameters);

  Snapshot TakeSnapshot();
  void LoadSnapshot(const Snapshot& snapshot);

private:
  Snapshot data;
};

// The gas price voter contains local state used to vote on the current gas price. The node votes to
// increase the gas price whenever the executed block latency starts to increase, as an end-to-end
// backpressure mechanism in extreme situations.
//
// Note that this not "protocol enshrined" logic, and we can change this without requiring a hard
// fork as it only impacts the vote for this node. This also means this logic is not required to be
// deterministic or preserved across node restarts.
//
// The current logic votes based on the maximum observed backend execution latency over the previous
// N blocks.
struct GasPriceVoter {
  GasPriceVoter(const ChainParameters& chain_parameters);

  void AddExecutionLatencySample(RealClock::duration latency);
  uint256 GetGasPriceVote(LedgerBlockNumber current_block_number) const;

private:
  ChainParameters chain_parameters;
  std::deque<RealClock::duration> latency_samples;
};

}  // namespace somnia