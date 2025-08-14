#!/usr/bin/env bash

set -e -x

# Work from the project directory.
cd "$(dirname "$0")/../../.."
source "ci/includes/common.sh"

# Build and upload a docker image.
IMAGE_VERSION="$(createBuildVersion)"
./ci/docker/binaries/build-and-push-somnia.sh $IMAGE_VERSION

# Create a release name.
RELEASE_NAME="integration"

# Deploy the helm chart.
pushd "ci/helm/integration"

    # Connect to the dev cluster.
    gcloud container clusters get-credentials som-dev-eu --region europe-west4 --project somnia-devnet-infra

    # Check to see if any deployment already exists in this cluster.
    if [[ $(helm ls --all --short) ]]; then
        echo "There is already a release $(helm ls --all --short) in this cluster. Aborting."
        exit 1
    fi

    # Install the chart in the cluster.
    helm install "${RELEASE_NAME}" . \
        --set "imageTag=${IMAGE_VERSION}"

popd

echo "Integration test ${RELEASE_NAME} started successfully."
