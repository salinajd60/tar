#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/precompile_executor_test.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/json_encoding.h"
#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
using namespace somnia;

struct JSONPrecompileTest {
  std::string Input;
  std::string Expected;
  std::string Name;
  std::uint64_t Gas;
  bool NoBenchmark;
};

static std::vector<JSONPrecompileTest> LoadTestFile(const std::string& filename) {
  static const std::string relative_test_dir = "somnia/execution/evm_test_data/precompiles";

  fs::path filepath = fs::current_path() / relative_test_dir / filename;
  std::ifstream file{filepath};
  if (!file) {
    throw std::runtime_error("Could not open test file: " + filepath.string());
  }
  std::string test_file_json{std::istreambuf_iterator<char>(file),
                             std::istreambuf_iterator<char>()};

  std::vector<JSONPrecompileTest> parsed_tests;
  json::DeserialiseJSONChecked(test_file_json, parsed_tests);

  return parsed_tests;
}

struct JSONPrecompileTestFail {
  std::string Input;
  std::string Name;
};

static std::vector<JSONPrecompileTestFail> LoadFailTestFile(const std::string& filename) {
  static const std::string relative_test_dir = "somnia/execution/evm_test_data/precompiles";

  fs::path filepath = fs::current_path() / relative_test_dir / filename;
  std::ifstream file{filepath};
  if (!file) {
    throw std::runtime_error("Could not open test file: " + filepath.string());
  }

  std::string test_file_json{std::istreambuf_iterator<char>(file),
                             std::istreambuf_iterator<char>()};

  std::vector<JSONPrecompileTestFail> parsed_tests;
  json::DeserialiseJSONChecked(test_file_json, parsed_tests);

  return parsed_tests;
}

VersionedProtocolParameters GetEthereumVersionedParameters() {
  // We use the Ethereum gas model for these tests as the test cases come directly from geth.
  VersionedProtocolParameters parameters;
  HardForkBlockParameters::ApplyEthereumGasParameters(parameters);
  return parameters;
}

// TestJSON is a parameterized test that runs a series of JSON tests for a given precompile.
struct TestJSON : public PrecompileExecutorTest,
                  testing::WithParamInterface<std::tuple<std::uint32_t, std::string>> {};

TEST_P(TestJSON, TestJson) {
  // Use the Ethereum versioned parameters for these tests as they come from geth.
  versioned_parameters = GetEthereumVersionedParameters();

  auto [precompile_addr, test_file] = GetParam();
  std::vector<JSONPrecompileTest> tests = LoadTestFile(test_file);
  EXPECT_TRUE(!tests.empty());

  spdlog::info("Loaded {} test(s) from file {} for precompile 0x{:02x}", tests.size(), test_file,
               precompile_addr);

  for (const JSONPrecompileTest& test : tests) {
    std::size_t total_gas_consumed = resource_manager.GetTotalGasConsumed();

    EvmCallFrameResult result =
        ExecutePrecompile(AddressFromInt(precompile_addr), HexToBytes(test.Input));

    std::size_t gas_consumed = resource_manager.GetTotalGasConsumed() - total_gas_consumed;

    std::string failure_message = "In test: \"" + test.Name + "\"";

    EXPECT_EQ(result.status, EvmExecutionStatus::SUCCESS) << failure_message;
    EXPECT_EQ(BytesToHexNoPrefix(result.data), test.Expected) << failure_message;
    EXPECT_EQ(gas_consumed, test.Gas) << failure_message;

    spdlog::info("{} passed!", test.Name);
  }

  spdlog::info("{} tests passed!", tests.size());
}

// TestJSONFail is the same as TestJSON, but with different test files that are expected to fail.
struct TestJSONFail : public TestJSON {};
TEST_P(TestJSONFail, TestJsonFail) {
  // Use the Ethereum versioned parameters for these tests as they come from geth.
  versioned_parameters = GetEthereumVersionedParameters();

  auto [precompile_addr, test_file] = GetParam();
  std::vector<JSONPrecompileTestFail> tests = LoadFailTestFile(test_file);
  EXPECT_TRUE(!tests.empty());

  spdlog::info("Loaded {} test(s) from file {} for precompile 0x{:02x}", tests.size(), test_file,
               precompile_addr);

  for (const JSONPrecompileTestFail& test : tests) {
    EvmCallFrameResult result =
        ExecutePrecompile(AddressFromInt(precompile_addr), HexToBytes(test.Input));

    const std::string failure_message = "In test: \"" + test.Name + "\"";

    EXPECT_EQ(result.status, EvmExecutionStatus::PRECOMPILE_REVERTED) << failure_message;

    spdlog::info("{} passed!", test.Name);
  }

  spdlog::info("{} tests passed!", tests.size());
}

#define TEST_JSON(name, address, filename) \
  INSTANTIATE_TEST_SUITE_P(name, TestJSON, testing::Values(std::make_tuple(address, filename)))

#define TEST_JSON_FAIL(name, address, filename) \
  INSTANTIATE_TEST_SUITE_P(name, TestJSONFail, testing::Values(std::make_tuple(address, filename)))

TEST_JSON(ECRecover, 0x01, "ecRecover.json");
TEST_JSON(ModExp_EIP2565, 0x05, "modexp_eip2565.json");
TEST_JSON(Blake2F, 0x09, "blake2F.json");
TEST_JSON(EcAdd, 0x06, "bn256Add.json");
TEST_JSON(EcMul, 0x07, "bn256ScalarMul.json");
TEST_JSON(EcPairing, 0x08, "bn256Pairing.json");
TEST_JSON(PointEvaluation, 0x0a, "pointEvaluation.json");

TEST_JSON_FAIL(Fail_Blake2F, 0x09, "fail-blake2f.json");
