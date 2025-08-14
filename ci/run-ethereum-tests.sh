#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."

# Run the ethereum tests with Ethereum gas semantics disabled, to cover the Prism tests.
bazel run \
  --config debug \
  //somnia/test/thinkpol:run_ethereum_tests_no_trace

# Then run them with Ethereum gas semantics enabled, to cover the Ethereum tests.
bazel run \
  --config thinkpol \
  --config debug \
  //somnia/test/thinkpol:run_ethereum_tests_no_trace