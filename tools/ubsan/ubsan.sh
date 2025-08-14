#!/usr/bin/env bash

# Set the UBSAN options but also the fuzztest output directory for any fuzzing
# repros (the fuzztest config also runs UBSAN which is why we can put the ENV
# variable here).
FUZZTEST_REPRODUCERS_OUT_DIR="/tmp/fuzztest" UBSAN_OPTIONS="suppressions=tools/ubsan/ubsan-suppressions.txt:print_stacktrace=1:halt_on_error=1:abort_on_error=1" "$@"