#include "somnia/execution/ethereum_storage_gas_manager.h"
#include "somnia/test/thinkpol/thinkpol.h"
#include "somnia/test/thinkpol/thinkpol_cuthbert.h"
#include "somnia/test/thinkpol/thinkpol_ethereum.h"
#include "somnia/test/thinkpol/thinkpol_prism.h"

#include <gtest/gtest.h>
#include <spdlog/spdlog.h>
#include <cctype>
#include <cstdint>
#include <regex>

using namespace somnia;

// List of regex rules for skipping broken or unsupported state tests, based on their GTest names.
//
// Matches are partial, e.g. "\d" skips any test with a digit in its name.
static const std::vector<std::regex> kStateTestSkipList = {
    // Skip stTimeConsuming/CALLBlake2f_MaxRounds.json - this is unreasonably slow.
    std::regex("Blake2fMaxRounds"),
};

struct TestUnit {
  std::string gtest_name;
  std::string test_file_path;
};

// Run a single test case from a JSON Thinkpol test file.
template <typename ThinkpolTestHarness>
void RunStateTest(const TestUnit& test_unit) {
  if (spdlog::get_level() <= spdlog::level::debug) {
    // Allow full log lines in order to see all printed JSON.
    LoggingInitialiser::OverrideFormatter(std::numeric_limits<std::size_t>::max());

    // And output the execution traces.
    spdlog::set_level(spdlog::level::trace);
  }

  // Run the test.
  ThinkpolTestHarness harness{test_unit.test_file_path};
  bool result = harness.RunTest();
  EXPECT_TRUE(result);
}

namespace fs = std::filesystem;

// Retrieve paths to all the json files within a hierarchy.
std::vector<std::string> FindTestFiles(const fs::path& base_path) {
  std::vector<std::string> files;
  for (const auto& entry : fs::recursive_directory_iterator(base_path)) {
    if (entry.is_regular_file() && entry.path().extension() == ".json") {
      std::string relative_path_str = fs::path(entry.path()).lexically_relative(base_path).string();
      files.push_back(relative_path_str);
    }
  }
  return files;
}

// Build a GTest name for a test unit, labouring under the miserable constraint of being
// alphanumeric-only.
std::string BuildGTestName(const std::string& file_path) {
  // Start with the test file's path within its collection.
  // (We're ignoring the names used within the test files, they're too long and unwieldy to be
  // usable here.)
  std::string test_file_str = file_path;

  // Remove the ".json" suffix.
  test_file_str.erase(test_file_str.size() - 5);

  // Prepare for deleting non-alphanumeric characters.
  // This isn't a general approach for preventing collisions, the goal is to preserve readability
  // as far as possible while preventing collisions of our actually-existing test set.
  for (size_t i = 0; i + 1 < test_file_str.size(); ++i) {
    char& this_char = test_file_str[i];
    char& next_char = test_file_str[i + 1];
    if (!std::isalnum(this_char)) {
      if (std::isalpha(next_char)) {
        // Use uppercase letters immediately after non-alphanumerics, so we don't get the
        // "experts exchange" -> "expertsexchange" problem.
        next_char = std::toupper(next_char);
      }
      if (std::isdigit(next_char)) {
        // For readability, we prefer to delete non-alphanums rather than replace them with
        // nonsense, but need to in this case to prevent a class of collisions, e.g. between
        // foo_00 and foo0_0.
        // Also distinguish between + and -, jeez.
        this_char = (this_char == '+') ? 'Z' : 'X';
      }
    }
  }

  // And now delete the forbidden chars.
  test_file_str.erase(std::remove_if(test_file_str.begin(), test_file_str.end(),
                                     [](unsigned char c) { return !std::isalnum(c); }),
                      test_file_str.end());

  return test_file_str;
}

// Check a test name against our skip rules.
bool ShouldSkipTest(std::string gtest_name) {
  for (const std::regex& skip_rule : kStateTestSkipList) {
    if (std::regex_search(gtest_name, skip_rule)) {
      return true;
    }
  }
  return false;
}

// Discover all the test files whose gtest names pass the skip list.
std::vector<TestUnit> FindAllStateTestUnits() {
  std::vector<TestUnit> test_units;

#define STRINGIZE(x) #x
#define STRINGIZE_VALUE_OF(x) STRINGIZE(x)
#ifndef ETHEREUM_TEST_DIRECTORY
  // This is set in the BUILD file.
#error "Please define ETHEREUM_TEST_DIRECTORY to point to the test directory name"
#endif

  fs::path state_tests_path = fs::current_path() / "external" /
      (std::string{"_main~_repo_rules~"} + STRINGIZE_VALUE_OF(ETHEREUM_TEST_DIRECTORY)) /
      "GeneralStateTests";
  std::vector<std::string> state_test_files = FindTestFiles(state_tests_path);

  std::uint64_t num_skipped = 0;
  for (const std::string& rel_test_file_path : state_test_files) {
    std::string abs_test_file_path = (state_tests_path / rel_test_file_path).string();
    std::string gtest_name = BuildGTestName(rel_test_file_path);
    if (ShouldSkipTest(gtest_name)) {
      num_skipped++;
      continue;
    }
    test_units.emplace_back(TestUnit{gtest_name, abs_test_file_path});
  }

  // Sort the tests so that they are ran in a stable order.
  std::sort(test_units.begin(), test_units.end(),
            [](const auto& a, const auto& b) { return a.gtest_name < b.gtest_name; });

  spdlog::debug("Loaded {} tests from {}. {} were skipped.", test_units.size(),
                state_tests_path.string(), num_skipped);
  return test_units;
}

class EthereumStateTest : public ::testing::TestWithParam<TestUnit> {};

TEST_P(EthereumStateTest, RunEthereumInterpreterCompatibilityTest) {
  if (!kTestingWithEthereumGasModel) {
    spdlog::warn(
        "`RunEthereumInterpreterCompatibilityTest` requires `kTestingWithEthereumGasModel` to be"
        "set. "
        "Skipping test.");
    return;
  }
  RunStateTest<EthereumThinkpolHarness>(GetParam());
}

TEST_P(EthereumStateTest, RunPrismInterpreterEquivalenceTest) {
  if (kTestingWithEthereumGasModel) {
    spdlog::warn(
        "`RunPrismInterpreterEquivalenceTest` requires `kTestingWithEthereumGasModel` to not be "
        "set. "
        "Skipping test.");
    return;
  }
  spdlog::set_level(spdlog::level::info);
  RunStateTest<PrismThinkpolHarness>(GetParam());
}

TEST_P(EthereumStateTest, RunCuthbertTest) {
  if (kTestingWithEthereumGasModel) {
    spdlog::warn(
        "`RunCuthbertTest` requires `kTestingWithEthereumGasModel` to not be "
        "set. Skipping test.");
    return;
  }
  if (GetParam().gtest_name.contains("Performance")) {
    return;
  }
  RunStateTest<CuthbertThinkpolHarness>(GetParam());
}

auto GetNameForTestUnit = [](const ::testing::TestParamInfo<TestUnit>& info) {
  return info.param.gtest_name;
};

INSTANTIATE_TEST_SUITE_P(EthereumStateTests, EthereumStateTest,
                         ::testing::ValuesIn(FindAllStateTestUnits()), GetNameForTestUnit);

int RunMainOnExecutionThread(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

int main(int argc, char** argv) {
  // We run the Ethereum tests on a dedicated execution thread, started with the correct stack size
  // required for the TransactionExecutor. We place all tests on this thread in order to avoid
  // starting and stopping a thread (and its thread local storage) for each test.
  int result = 0;
  {
    BackgroundThread execution_thread{
        "execution", [&](IsRunningFlag&) { result = RunMainOnExecutionThread(argc, argv); },
        kExecutionThreadStackSize};
  }
  return result;
}