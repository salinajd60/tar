#include "absl/flags/flag.h"
#include "absl/strings/match.h"
#include "fuzztest/init_fuzztest.h"
#include "gtest/gtest.h"
#include "somnia/lib/common.h"
#include "somnia/lib/kzg4844.h"

using namespace somnia;

ABSL_FLAG(std::size_t, num_replicas, 1, "The number of replica processes spawned.");

// We support the test being able to be ran on a separate thread which has a large stack appropriate
// for execution. This define is set in `BUILD` where required.
#ifndef SOMNIA_TEST_MAIN_RUN_WITH_LARGE_STACK
#define SOMNIA_TEST_MAIN_RUN_WITH_LARGE_STACK 0
#endif

int main(int argc, char** argv) {
  // Start gtest and parse the CLI flags.
  testing::InitGoogleTest(&argc, argv);
  fuzztest::ParseAbslFlags(argc, argv);

  // Disable the preloading of the `Kzg4844` library, as it is very slow and not required for any
  // tests. The library will be lazily loaded on first use.
  Kzg4844::DisableLibraryPreload();

  // Pull out the number of process replicas to run the tests.
  std::size_t num_replicas = absl::GetFlag(FLAGS_num_replicas);

  // Create a lambda that runs a test/fuzz replica.
  auto run_replica = [&] {
    // Initialise fuzztest.
    fuzztest::InitFuzzTest(&argc, &argv);

    if (SOMNIA_TEST_MAIN_RUN_WITH_LARGE_STACK) {
      // We want to run the tests on a thread setup for a large stack.
      int result = 0;
      {
        BackgroundThread execution_thread{"test", [&](IsRunningFlag&) { result = RUN_ALL_TESTS(); },
                                          kExecutionThreadStackSize};
      }
      return result;
    } else {
      // Run the tests on the main thread.
      return RUN_ALL_TESTS();
    }
  };

  if (num_replicas == 1) {
    // The number of replicas is one, so run in this process and return the result directly.
    return run_replica();
  } else {
    // There are multiple replicas. Run over separate processes as fuzztest/libfuzzer can only run
    // as a single per-process instance. This will fatally exit the parent if any child exits
    // non-zero.
    ParallelForEachInNewProcesses(num_replicas, [&](auto) { run_replica(); });
    return 0;
  }
}
