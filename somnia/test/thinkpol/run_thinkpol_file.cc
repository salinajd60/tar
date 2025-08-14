#include "somnia/lib/common_basic.h"
#include "somnia/test/thinkpol/thinkpol_ethereum.h"
#include "somnia/test/thinkpol/thinkpol_prism.h"
#include "thinkpol_cuthbert.h"
#include <gflags/gflags.h>
#include <spdlog/spdlog.h>

using namespace somnia;

enum class TestMode : std::uint32_t {
  INTERPRETER_TO_ETHEREUM = 0,
  COMPILER_TO_INTERPRETER = 1,
  CUTHBERT_TO_INTERPRETER = 2,
};

DEFINE_string(test_file, "", "The path to the Thinkpol test file.");
DEFINE_uint32(thinkpol_test_mode, static_cast<std::uint32_t>(TestMode::INTERPRETER_TO_ETHEREUM),
              "The chosen thinkpol test mode.");

int RunMainOnExecutionThread(int argc, char** argv) {
  gflags::ParseCommandLineFlags(&argc, &argv, true);
  if (FLAGS_test_file == "") {
    spdlog::critical("Need to provide --test_file.");
    return -1;
  }

  switch (static_cast<TestMode>(FLAGS_thinkpol_test_mode)) {
  case (TestMode::INTERPRETER_TO_ETHEREUM): {
    return EthereumThinkpolHarness(FLAGS_test_file).RunTest() ? 0 : 1;
  }
  case (TestMode::COMPILER_TO_INTERPRETER): {
    return PrismThinkpolHarness(FLAGS_test_file).RunTest() ? 0 : 1;
  }
  case (TestMode::CUTHBERT_TO_INTERPRETER): {
    return CuthbertThinkpolHarness{FLAGS_test_file}.RunTest() ? 0 : 1;
  }
  default: {
    // This is an unknown mode.
    RELEASE_ASSERT(false);
    return 1;
  }
  }
}

int main(int argc, char** argv) {
  // We run the Thinkpol tests on a dedicated execution thread, started with the correct stack size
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