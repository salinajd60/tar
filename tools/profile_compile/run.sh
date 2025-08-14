#!/bin/bash

set -e -x

# Get the bazel target.
BAZEL_TARGET=${1:-"//somnia"}

# And the bazel config.
BAZEL_CONFIG="debug"

# Find the current script directory.
SCRIPT_DIR="$(dirname "$(readlink -f "$0")")"

# Move to the project directory.
PROJECT_DIR="$SCRIPT_DIR/../.."
cd $PROJECT_DIR

# Then find the command to run, using the python script.
INVOCATION=$(python3 "$SCRIPT_DIR/get_compile_command.py" $BAZEL_TARGET $BAZEL_CONFIG)

# Then build the target, required to get the dependencies in place.
bazel build --config $BAZEL_CONFIG $BAZEL_TARGET

# This is needed to give clang the right permissions for certain build artifacts.
chmod -R 777 bazel-out

# Then run the command, with -ftime-trace appended on the end.
time eval "$INVOCATION -ftime-trace"

# Then copy the JSON.
cp bazel-out/k8-dbg/bin/somnia/_objs/somnia/main.pic.json profile.json

echo "Load profile.json into chrome://tracing"