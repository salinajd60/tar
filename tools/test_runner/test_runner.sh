#!/usr/bin/env bash

set -e -x

# Determine if the test should be ran in parallel.
if [ -e "tools/test_runner/run_in_parallel_marker.txt" ]; then
  echo "Running test with gtest-parallel"

  # Get the path to the gtest-parallel binary.
  GTEST_PARALLEL="external/_main~_repo_rules~gtest_parallel/gtest-parallel"

  # And run the tests in parallel.
  $GTEST_PARALLEL "$@"

else

  # Run the test directly.
  "$@"

fi
