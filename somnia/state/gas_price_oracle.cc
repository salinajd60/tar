#include "somnia/state/gas_price_oracle.h"
#include "somnia/state/block.h"
#include "somnia/storage/storage_key.h"

using namespace somnia;

// Gauge metric for the current execution gas price.
inline GaugeMetric<std::uint64_t> kCurrentGasPriceVote{"execution_gas_price_vote"};

void GasPriceOracle::SetGasPriceForNextBlock(uint256 gas_price) {
  data.current_gas_price = gas_price;
}

const uint256& GasPriceOracle::ExecutionGasPrice() const {
  return data.current_gas_price;
}

uint256 GasPriceOracle::GetGasPrice(const Optional<uint256>& gas_price,
                                    const VersionedProtocolParameters& parameters) {
  if (gas_price) {
    return *gas_price;
  }
  return parameters.base_execution_gas_price;
}

GasPriceOracle::Snapshot GasPriceOracle::TakeSnapshot() {
  return data;
}

void GasPriceOracle::LoadSnapshot(const GasPriceOracle::Snapshot& snapshot) {
  data = snapshot;
}

GasPriceVoter::GasPriceVoter(const ChainParameters& chain_parameters)
: chain_parameters{chain_parameters} {}

void GasPriceVoter::AddExecutionLatencySample(RealClock::duration latency) {
  latency_samples.emplace_back(latency);
  while (latency_samples.size() > chain_parameters.local_parameters.gas_price_voting_parameters
                                      .gas_price_voting_num_latency_samples) {
    latency_samples.pop_front();
  }
}

uint256 GasPriceVoter::GetGasPriceVote(LedgerBlockNumber current_block_number) const {
  // Get the maximum latency over all samples.
  RealClock::duration maximum_latency = std::chrono::seconds(0);
  for (auto latency : latency_samples) {
    maximum_latency = std::max(maximum_latency, latency);
  }

  // And see how many multiples of our interval this is.
  std::uint64_t num_doubles = maximum_latency /
      chain_parameters.local_parameters.gas_price_voting_parameters
          .gas_price_vote_doubling_interval;

  // And cap this to a maximum doubling interval, which caps the maximum gas price (and avoids
  // overflow below).
  num_doubles = std::min(num_doubles,
                         chain_parameters.local_parameters.gas_price_voting_parameters
                             .gas_price_vote_maximum_num_doubles);

  // Get the versioned parameters for this block.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(current_block_number);

  // Then calculate this vote.
  uint256 gas_price_vote = versioned_parameters.base_execution_gas_price << num_doubles;

  kCurrentGasPriceVote.Set(gas_price_vote.ClampTo64Bit());
  return gas_price_vote;
}
