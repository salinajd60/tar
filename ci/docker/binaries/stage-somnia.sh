#!/usr/bin/env bash
set -e -x

source "ci/includes/common.sh"

# Default values and arguments
BUILD_CONFIG=${SOMNIA_BUILD_CONFIG:-release}
STAGE_DIR=${1?"The stage directory to add into the docker image"}
IMAGE_VERSION=${2:-"$(createBuildVersion)-${BUILD_CONFIG:-}"}

SOMNIA_BUILD_VERSION="$IMAGE_VERSION"
if [[ -n "$OVERRIDE_SOMNIA_BUILD_VERSION" ]]; then
    SOMNIA_BUILD_VERSION="$OVERRIDE_SOMNIA_BUILD_VERSION"
fi

# Create static and dynamic folders
mkdir -p $STAGE_DIR/static
mkdir -p $STAGE_DIR/dynamic

# Build the somnia binary, setting the build version to the image tag
bazel build \
    --config $BUILD_CONFIG \
    --define SOMNIA_BUILD_VERSION=$SOMNIA_BUILD_VERSION \
    //somnia

# Copy the binary into the dynamic staging file
cp bazel-bin/somnia/somnia $STAGE_DIR/dynamic/somnia

if [ -n "$INCLUDE_TEST_USER_SET" ]; then
    # Add test user set if required
    ./ci/ensure-test-user-set-exists.sh "$BUILD_CONFIG"
    cp test_user_set.bin "$STAGE_DIR/static/test_user_set.bin"
fi
