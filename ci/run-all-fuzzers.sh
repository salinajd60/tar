#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."

FUZZ_DURATION="${BUILD_FUZZ_DURATION:-60s}"

FLAGS=""

if [ -n "${BUILD_CI+x}" ]; then
  FLAGS+=" --config ci-premerge --color yes --experimental_ui_max_stdouterr_bytes=1073741819 --test_timeout=18000"
fi

# Run the fuzzer configuration.
FLAGS+=" --config fuzztest"

# Run a replica for each physical core.
NUM_PHYSICAL_CORES=$(lscpu | awk '/^Core\(s\) per socket:/ {cores=$4} /^Socket\(s\):/ {sockets=$2} END {print cores * sockets}')
FLAGS+=" --test_arg=--num_replicas=$NUM_PHYSICAL_CORES"

# Only run the fuzzers.
FLAGS+=" --test_arg=--fuzz_for=$FUZZ_DURATION"

# We reduce the parallelism when compiling the fuzzers as they use more memory per job.
FLAGS+=" --jobs $(($(nproc) / 2))"

# Build the project with the correct number of jobs.
bazel build $FLAGS //somnia/...

# Then run all test binaries in serial, as we are replicating over all cores.
bazel test $FLAGS --test_output=errors --jobs=1 //somnia/...
