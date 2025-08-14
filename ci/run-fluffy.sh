#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."

bazel run //somnia/test/fluffy