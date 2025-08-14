#!/bin/bash

set -e -x

cd "$(dirname "$0")/../.."
source "ci/includes/common.sh"

# Build the container.
BUILD_CONFIG=${SOMNIA_BUILD_CONFIG:-release}
IMAGE_VERSION="$(createBuildVersion)-${BUILD_CONFIG:-}"
if [ -z ${BUILD_SKIP_IMAGE_BUILD+x} ]; then
    # Skip uploading the docker container, instead just tagging it locally.
    export SKIP_DOCKER_UPLOAD=1

    # Build in thinkpol mode, so that we use the Ethereum gas model.
    export SOMNIA_BUILD_CONFIG=thinkpol

    # Don't build to the public repository.
    unset BUILD_PUBLIC

    # Change the IMAGE_VERSION to a fixed local tag, to avoid polluting the actual tag.
    IMAGE_VERSION="somnia_hive"

    # Then build and tag the image.
    ./ci/docker/binaries/build-and-push-somnia.sh $IMAGE_VERSION
fi

# Then download the hive library, which we have patched to support Somnia.
bazel build @hive

# Then get the directory to hive.
HIVE_DIR=$(bazel info execution_root)/external/_main~_repo_rules~hive

# Clean the results directory.
RESULTS_DIR="$(pwd)/ci/hive/results"
rm -rf $RESULTS_DIR || true

if [ -n "$BUILD_SKIP_IMAGE_BUILD" ]; then
    # We are not building the image locally, so login to the docker registry.
    gcloud auth configure-docker --quiet "europe-docker.pkg.dev"

    # Ensure we have the docker image locally. The hive docker setup has issues pulling from private repositories.
    docker pull europe-docker.pkg.dev/somnia-global-infra/containers/somnia:$IMAGE_VERSION
fi

# Ensure go is in PATH
if [ ! -z "${GOROOT+x}" ]; then
    export PATH="${GOROOT}/bin:${PATH}"
fi

# Then move to hive.
pushd $HIVE_DIR
    # Create the client file.
    CLIENT_FILE=$(mktemp -d)/client.yaml
    cat >$CLIENT_FILE <<EOL
- client: somnia
  build_args:
    tag: $IMAGE_VERSION
EOL

    # Build hive.
    go build .

    # Run hive.
    ./hive \
        --client-file=$CLIENT_FILE \
        --sim="^ethereum/rpc$" \
        --results-root $RESULTS_DIR
popd

echo "Hive results in $RESULTS_DIR"
