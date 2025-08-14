#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."

bazel build //somnia/test/fluffy
cp bazel-bin/somnia/test/fluffy/fluffy somnia-fluffy
