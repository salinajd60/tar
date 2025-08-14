#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."

FLAGS=""

if [ -n "${BUILD_CI+x}" ]; then
  FLAGS+=" --config ci-premerge --color yes --experimental_ui_max_stdouterr_bytes=1073741819"
fi

if [ -n "${BUILD_ASAN+x}" ]; then
  FLAGS+=" --config asan"
elif [ -n "${BUILD_TSAN+x}" ]; then
  FLAGS+=" --config tsan"
elif [ -n "${BUILD_UBSAN+x}" ]; then
  FLAGS+=" --config ubsan"
fi

# Build the project
bazel test $FLAGS --test_output=errors //somnia/...
