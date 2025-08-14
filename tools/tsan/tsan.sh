#!/usr/bin/env bash

TSAN_OPTIONS="suppressions=tools/tsan/tsan-suppressions.txt history_size=7 handle_abort=1 halt_on_error=1" "$@"