#!/bin/bash

set -e -x

OUTPUT_FILE="$(realpath ${1})"

cd "$(dirname "$0")/../"

# Choose the target to build. This must contain a single cc file, which is the unit that is traced.
TARGET=//somnia/node:node_test_limited

# Load the compile information for somnia/main.cc
COMPILE_INFO=$(bazel aquery --output=jsonproto --config debug "mnemonic(\"CppCompile\", $TARGET)")

# Then extract the compile command which compiles this file.
COMMAND=$(echo $COMPILE_INFO | jq -r '[.actions[0].arguments[]] | join(" ")')

# And create an output directory for the object file, as the trace file is also placed there.
OUTPUT_DIR=$(mktemp -d)

# And replace the output object directory.
COMMAND=$(echo "$COMMAND" | sed -E "s|(-o[[:space:]]+)[^[:space:]]+|\1${OUTPUT_DIR}/object.s|")

# And add -ftime-trace, which outputs our compile time trace.
COMMAND="$COMMAND -ftime-trace"

# This is needed to give clang the right permissions for certain build artifacts.
chmod -R 777 bazel-out

# Then run the command.
time eval "$COMMAND"

# And move the trace to the output file.
cp "$OUTPUT_DIR/object.json" $OUTPUT_FILE

echo "Trace file output to $OUTPUT_FILE. Open in chrome://tracing/"
 