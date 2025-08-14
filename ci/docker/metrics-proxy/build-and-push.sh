#!/usr/bin/env bash

# Exit immediately if a command exits with a non-zero status
set -e
# Treat unset variables as an error and exit immediately
set -u
# If a command in a pipeline fails, the entire pipeline fails
set -o pipefail

declare -r PUSHGATEWAY_VERSION="v1.10.0"
declare -r IMAGE_REGISTRY="europe-docker.pkg.dev/somnia-global-infra/containers"
declare -r IMAGE_REPOSITORY="${IMAGE_REGISTRY}/metrics-proxy"

declare GIT_SHA
GIT_SHA=$(git rev-parse --short HEAD)

declare -r IMAGE_TAG="${PUSHGATEWAY_VERSION}-${GIT_SHA}"

# Then move into the project directory.
cd "$(dirname "$0")/../../.."
source "ci/includes/common.sh"

# Create the docker image.
pushd "ci/docker/metrics-proxy"

  docker build . \
    --platform linux/amd64 \
    --tag "${IMAGE_REPOSITORY}:${IMAGE_TAG}" \
    --file Dockerfile

  if [[ -z ${SKIP_DOCKER_UPLOAD:-""} ]]; then
    docker push "${IMAGE_REPOSITORY}:${IMAGE_TAG}"
  fi

popd
