#!/usr/bin/env bash
set -xeuo pipefail

cd "$(dirname "$0")/.." || exit 1

EXTRA_CLANG_FLAGS=""
if [ -n "${BUILD_CI+x}" ]; then
  EXTRA_CLANG_FLAGS+=" --fcolor-diagnostics"
fi

CLANG_FORMAT="clang-format-19"

# Check if clang-format exists
if ! command -v $CLANG_FORMAT &> /dev/null; then
    echo "Error: $CLANG_FORMAT not found. Please install $CLANG_FORMAT"
    echo "Try: sudo apt-get install $CLANG_FORMAT"
    exit 1
fi

# Run clang-format on all C++ source files
find somnia -type f -name "*.cc" -o -name "*.h" | xargs $CLANG_FORMAT $EXTRA_CLANG_FLAGS --dry-run --Werror -i

# Run buildifier on Bazel files
buildifier -r --lint=warn --mode=check --warnings=-duplicated-name,-constant-glob,-module-docstring,-function-docstring .

# Run bash -n to check bash syntax of all .sh files (not fool-proof, but catches low hanging fruit)
find . -type f -name "*.sh" -exec bash -n {} \;