#include "somnia/state/gas_price_oracle.h"
#include "somnia/state/block.h"
#include "somnia/test/common.h"
#include "somnia/test/verify_metrics.h"
#include <gtest/gtest.h>

namespace somnia {

struct GasPriceOracleTest : public ::testing::Test {
  LedgerBlockNumber current_block_number = 20;
  VersionedProtocolParameters versioned_parameters = [&] {
    VersionedProtocolParameters parameters;
    parameters.base_execution_gas_price = NanoSomi(100);
    parameters.enable_dynamic_gas_price = true;
    return parameters;
  }();
  ChainParameters chain_parameters = [&] {
    ChainParameters parameters;
    parameters.local_parameters.gas_price_voting_parameters.gas_price_vote_doubling_interval =
        std::chrono::milliseconds(600);
    parameters.protocol_parameters.AddVersionedParameters(
        10, [&](auto& parameters) { parameters = versioned_parameters; });
    return parameters;
  }();

  static constexpr uint256 kExecutionGasPrice = NanoSomi(100);
  static constexpr std::size_t kBlocksPerWindow = 5;
  GasPriceOracle oracle;
  GasPriceVoter voter{chain_parameters};
};

TEST_F(GasPriceOracleTest, UpdateGasPrice) {
  oracle.SetGasPriceForNextBlock(kExecutionGasPrice);
  EXPECT_EQ(oracle.ExecutionGasPrice(), kExecutionGasPrice);
}

TEST_F(GasPriceOracleTest, GetGasPriceWithSpecifiedGasPrice) {
  Optional<uint256> specified_gas_price = NanoSomi(300);
  EXPECT_EQ(oracle.GetGasPrice(specified_gas_price, versioned_parameters), NanoSomi(300));
}

TEST_F(GasPriceOracleTest, GetGasPriceWithNoSpecifiedGasPrice) {
  Optional<uint256> no_gas_price;
  // Should return the latest versioned parameters.
  EXPECT_EQ(oracle.GetGasPrice(no_gas_price, versioned_parameters), NanoSomi(100));
}

TEST_F(GasPriceOracleTest, Snapshot) {
  oracle.SetGasPriceForNextBlock(kExecutionGasPrice * 2);
  EXPECT_EQ(oracle.ExecutionGasPrice(), kExecutionGasPrice * 2);

  GasPriceOracle::Snapshot snapshot = oracle.TakeSnapshot();
  EXPECT_EQ(oracle.ExecutionGasPrice(), kExecutionGasPrice * 2);

  GasPriceOracle oracle2;
  oracle2.LoadSnapshot(snapshot);

  EXPECT_EQ(oracle.ExecutionGasPrice(), oracle2.ExecutionGasPrice());
}

TEST_F(GasPriceOracleTest, Voter) {
  // Expect the voter to output the base price before any samples.
  ASSERT_EQ(voter.GetGasPriceVote(current_block_number),
            versioned_parameters.base_execution_gas_price);

  // Add some latency samples for execution.
  voter.AddExecutionLatencySample(std::chrono::milliseconds(100));
  voter.AddExecutionLatencySample(std::chrono::milliseconds(200));
  voter.AddExecutionLatencySample(std::chrono::milliseconds(1000));
  voter.AddExecutionLatencySample(std::chrono::milliseconds(300));

  // Then check the current vote. This should be double the base fee as the maximum latency was
  // 1000ms, and we double every 600ms.
  ASSERT_EQ(voter.GetGasPriceVote(current_block_number),
            versioned_parameters.base_execution_gas_price * 2);

  // Then add lots of samples of low latency execution.
  for (std::size_t i = 0; i < 500; i++) {
    voter.AddExecutionLatencySample(std::chrono::milliseconds(i % 100));
  }

  // And expect the vote to drop down to the base price.
  ASSERT_EQ(voter.GetGasPriceVote(current_block_number),
            versioned_parameters.base_execution_gas_price);

  // Set an enormous latency.
  voter.AddExecutionLatencySample(std::chrono::hours(1));

  // And expect the vote to be bounded by a number of latency doubles.
  ASSERT_EQ(voter.GetGasPriceVote(current_block_number),
            versioned_parameters.base_execution_gas_price *
                (1 << chain_parameters.local_parameters.gas_price_voting_parameters
                          .gas_price_vote_maximum_num_doubles));
}

}  // namespace somnia
