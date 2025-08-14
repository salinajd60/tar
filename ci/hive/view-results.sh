#!/bin/bash

set -e -x

cd "$(dirname "$0")/../.."

# Download the hive library.
bazel build @hive

# Then get the directory to hive.
HIVE_DIR=$(bazel info execution_root)/external/_main~_repo_rules~hive

# Store the results directory.
RESULTS_DIR="$(pwd)/ci/hive/results"

# Then move to hive.
pushd $HIVE_DIR

    # Build hive viewer.
    go build ./cmd/hiveview

    # Run hive viewer.
    (sleep 1; echo "View results at http://localhost:8080/") &
    ./hiveview --serve --logdir $RESULTS_DIR

popd
