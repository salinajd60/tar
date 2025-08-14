#!/bin/bash

# This is what is invoked as the CC compiler (set in tools/bazel).

# We use clang-19
CLANG_COMPILER=clang-19

# Check this is installed.
if ! command -v ${CLANG_COMPILER} &> /dev/null
then
    echo "$CLANG_COMPILER could not be found. Please install $CLANG_COMPILER. This build will likely fail."
fi

if [ -n "$SOMNIA_STATIC_ANALYSE" ]; then

    # We exclude the standard libraries.
    COMPILER_DIR="$(realpath $($CLANG_COMPILER -v 2>&1 | grep "InstalledDir:" | awk '{print $2}')/..)"

    analyse_args=(
        # Use the specific clang version.
        --use-cc ${CLANG_COMPILER}
        --use-c++ ${CLANG_COMPILER}

        # Exit on any error.
        --status-bugs

        # Analyse all headers as well as cc files.
        -analyze-headers

        # Don't error on dependencies.
        --exclude external

        # Don't error on the standard library.
        --exclude $COMPILER_DIR

        # Don't error on dead stores (as they are benign).
        -disable-checker deadcode.DeadStores
    )

    # We have been configured to run the static analyser.
    scan-build "${analyse_args[@]}" ${CLANG_COMPILER} $@

else

    # Just run clang.
    ${CLANG_COMPILER} $@

fi