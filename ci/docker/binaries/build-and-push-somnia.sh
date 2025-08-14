#!/usr/bin/env bash

set -e -x
cd "$(dirname "$0")/../../.."
source "ci/includes/common.sh"

# Load or create the image version.
BUILD_CONFIG=${SOMNIA_BUILD_CONFIG:-release}
IMAGE_VERSION=${1:-"$(createBuildVersion)-${BUILD_CONFIG:-}"}

# Call stage-somnia to prepare the files
STAGE_DIR="$(mktemp -d)"
"$(dirname "$0")/stage-somnia.sh" "$STAGE_DIR" "$IMAGE_VERSION"

# Then build and publish this staged directory as a runtime docker image.
./ci/docker/runtime/build-and-push.sh "somnia" "$STAGE_DIR" "$IMAGE_VERSION"

# Then delete the stage directory.
rm -rf "$STAGE_DIR"