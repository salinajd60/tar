#!/bin/bash

set -eoux pipefail

cd "$(dirname "$0")/.."
source "ci/includes/common.sh"

# Download geth, which we've patched to keep running after a full sync so we can use it for its RPC.
bazel build @go_ethereum

# Then get the directory to goth.
geth_directory=$(bazel info execution_root)/external/_main~_repo_rules~go_ethereum

# Get the image version
IMAGE_REPOSITORY="europe-docker.pkg.dev/somnia-global-infra/containers"
IMAGE_NAME="geth-patched"
image_version="$(createBuildVersion)"
image_tag="$IMAGE_REPOSITORY/$IMAGE_NAME:$image_version"

# Build a container using their Dockerfile.
docker build \
  --tag "$image_tag" \
  "$geth_directory"

# Authenticate docker.
gcloud auth configure-docker --quiet "europe-docker.pkg.dev"

# Push container to cloud
docker push "$image_tag"
