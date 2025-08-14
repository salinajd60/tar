#!/usr/bin/env bash
set -xeuo pipefail

cd "$(dirname "$0")/.." || exit 1


CLANG_FORMAT="clang-format-19"

# Check if clang-format exists
if ! command -v $CLANG_FORMAT &> /dev/null; then
    echo "Error: $CLANG_FORMAT not found. Please install $CLANG_FORMAT"
    echo "Try: sudo apt-get install $CLANG_FORMAT"
    exit 1
fi

# Run clang-format on all C++ source files
find somnia -type f -name "*.cc" -o -name "*.h" | xargs $CLANG_FORMAT -i

# Run buildifier on Bazel files
buildifier -r --lint=fix .
