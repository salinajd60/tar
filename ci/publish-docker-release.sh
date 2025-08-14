#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."
source "ci/includes/common.sh"

# Load or create the build version, which must have already been published via `./ci/build-and-publish-release.sh`.
BUILD_CONFIG=${SOMNIA_BUILD_CONFIG:-release}
BUILD_VERSION=${1:-"$(createBuildVersion)-${BUILD_CONFIG:-}"}

# Download the released binary.
STAGE_DIR=$(mktemp -d)
mkdir -p $STAGE_DIR/static
mkdir -p $STAGE_DIR/dynamic
gcloud storage cp gs://somnia-releases/binaries/$BUILD_VERSION $STAGE_DIR/dynamic/somnia
chmod +x $STAGE_DIR/dynamic/somnia

# Then build and push the runtime docker image with this binary.
./ci/docker/runtime/build-and-push.sh "somnia" "$STAGE_DIR" "$BUILD_VERSION"
