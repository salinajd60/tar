#!/usr/bin/env bash

set -e -x

IMAGE_NAME="${1?"The name of the docker image"}"
FOLDER_TO_UPLOAD="${2?"The folder to add into the docker image"}"
IMAGE_VERSION="${3?"The image version to upload"}"

DEFAULT_REGISTRY="europe-docker.pkg.dev/somnia-global-infra/containers"
PUBLIC_REGISTRY="europe-west1-docker.pkg.dev/somnia-devnet-1731922160224/somnia-public-container"
IMAGE_REGISTRY="${4:-$DEFAULT_REGISTRY}"

# Choose the registry.
if [[ -n "$BUILD_PUBLIC" ]]; then
    IMAGE_REGISTRY="$PUBLIC_REGISTRY"
fi

# Convert the folder to upload into an absolute path.
FOLDER_TO_UPLOAD=$(readlink -m $FOLDER_TO_UPLOAD)

# Then move into the project directory.
cd "$(dirname "$0")/../../.."
source "ci/includes/common.sh"

# Create the docker image.
pushd "ci/docker/runtime"
    # Copy the folder to upload into the staged directory.
    rm -rf stage
    cp -r $FOLDER_TO_UPLOAD stage

    # Set target image name based on upload flag
    docker_repo="$IMAGE_REGISTRY/$IMAGE_NAME"
    docker_tag=$IMAGE_VERSION
    target_image="${docker_repo}:${docker_tag}"

    # Build the docker image
    docker build \
        --platform linux/amd64 \
        --tag "${target_image}" \
        --file "Dockerfile" \
        "."

    # Delete the stage directory.
    rm -rf stage

    if [ -z ${SKIP_DOCKER_UPLOAD+x} ]; then
        # Extract the artifacts host from the registry.
        ARTIFACTS_HOST=$(echo "$IMAGE_REGISTRY" | cut -d '/' -f 1)

        gcloud auth configure-docker --quiet "$ARTIFACTS_HOST"
        docker push "${target_image}"
    fi

    echo "${target_image}"
popd
