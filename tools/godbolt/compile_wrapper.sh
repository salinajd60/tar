#!/bin/bash

set -e -x

# Find the current script directory.
SCRIPT_DIR="$(dirname "$(readlink -f "$0")")"

# Move to the project directory.
PROJECT_DIR="$SCRIPT_DIR/../.."
cd $PROJECT_DIR

# Then find the command to run, using the python script.
INVOCATION=$(python3 "$SCRIPT_DIR/compile_wrapper.py" $@)

# This is needed to give clang the right permissions for certain build artifacts.
chmod -R 777 bazel-out

# Then run the command.
eval "$INVOCATION"
