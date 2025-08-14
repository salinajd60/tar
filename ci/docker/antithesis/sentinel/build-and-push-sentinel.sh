#!/usr/bin/env bash
set -e -x

# Builds and pushes the sentinel docker image to the antithesis registry
#
# Usage:
#   ./ci/docker/antithesis/build-and-push-sentinel.sh <image_version>
#
# Arguments:
#   image_version: The version tag for the image
#
# Example:
#   ./ci/docker/antithesis/build-and-push-sentinel.sh latest

# Default values
IMAGE_VERSION="${1:-latest}"

# This is an antithesis-owned registry.
ARTIFACTS_HOST="us-central1-docker.pkg.dev"
ANTITHESIS_REGISTRY="$ARTIFACTS_HOST/molten-verve-216720/improbable-repository"
SENTINEL_IMAGE="$ANTITHESIS_REGISTRY/somnia-sentinel:$IMAGE_VERSION"
SENTINEL_DIR="$(pwd)/ci/docker/antithesis/sentinel"


# Build the sentinel image
echo "Building sentinel image: $SENTINEL_IMAGE"
docker build -t "$SENTINEL_IMAGE" -f "$SENTINEL_DIR/Dockerfile" "$SENTINEL_DIR"

# Tag the image as latest as well
docker tag "$SENTINEL_IMAGE" "$ANTITHESIS_REGISTRY/somnia-sentinel:latest"

# Push the image to the registry if not skipped
if [ -z "$SKIP_DOCKER_UPLOAD" ]; then
    echo "Pushing sentinel image to registry: $SENTINEL_IMAGE"
    docker push "$SENTINEL_IMAGE"
    docker push "$ANTITHESIS_REGISTRY/somnia-sentinel:latest"
fi

echo "Sentinel image build complete: $SENTINEL_IMAGE" 