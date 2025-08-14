#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."

FLAGS=""

if [ -n "${BUILD_CI+x}" ]; then
  FLAGS+=" --config ci-premerge --color yes"
fi

# We reduce the parallelism when compiling the sanitisers as they use more memory per job.
JOB_DIVISOR="1"

if [ -n "${BUILD_ASAN+x}" ]; then
  JOB_DIVISOR="2"
  FLAGS+=" --config asan"
elif [ -n "${BUILD_TSAN+x}" ]; then
  JOB_DIVISOR="2"
  FLAGS+=" --config tsan"
elif [ -n "${BUILD_UBSAN+x}" ]; then
  JOB_DIVISOR="2"
  FLAGS+=" --config ubsan"
fi

JOBS=$(($(nproc) / $JOB_DIVISOR))
FLAGS+=" --jobs $JOBS"

# Build the project
bazel build $FLAGS //somnia/...
