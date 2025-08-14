#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."

if [ -n "${BUILD_CI+x}" ]; then
  echo '::group::Build'
  ./ci/build.sh
  echo '::endgroup::'
  echo '::group::Test'
  ./ci/test.sh
  echo '::endgroup::'
else
  ./ci/build.sh
  ./ci/test.sh
fi
