#!/bin/bash

set -e -x
cd "$(dirname "$0")/.."

# Allow specifying which config to use (default: release)
BUILD_CONFIG=${1:-release}

# See if we already have the generated test_user_set.bin.
if [ ! -f ./test_user_set.bin ]; then
    echo "Generating test user set using config: $BUILD_CONFIG"

    # Generate the test user set.
    bazel run --config $BUILD_CONFIG //somnia -- test create-test-user-set --num-test-users 110000 --output-path $(pwd)/test_user_set.bin
fi
