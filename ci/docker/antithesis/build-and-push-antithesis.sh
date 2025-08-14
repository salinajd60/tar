#!/usr/bin/env bash
set -e
source "ci/includes/common.sh"
source "ci/docker/antithesis/auth-helper.sh"

# Builds and pushes the antithesis configuration docker image along with the somnia image
#
# Usage:
#   ./ci/docker/antithesis/build-and-push-antithesis.sh [--skip-upload|-s] [--gremlin-transaction-log|-gt path/to/log] [--with-tsan|-t] [--no-prompt|-np]
#
# Arguments:
#   --skip-upload|-s: Skip the upload of the images to the antithesis registry
#   --gremlin-transaction-log: Path to transaction log file. If provided, gremlin services will be deployed and the transaction log will be used for the gremlin services
#   --with-tsan|-t: Use the antithesis_tsan build configuration instead of the default antithesis configuration
#   --no-prompt|-np: Skip the prompt to run locally at the end
#
# Example:
#   ./ci/docker/antithesis/build-and-push-antithesis.sh -s --gremlin-transaction-log ./transaction.log
#
#
# See ci/docker/antithesis/run-config.sh for running the generated configuration docker image

BUILD_CONFIG="antithesis"
NUM_NODES="${NUM_NODES:-4}"
GREMLIN_TRANSACTION_LOG_FILE=""
SKIP_PROMPT=0

# Parse command line arguments
while [[ $# -gt 0 ]]; do
    case $1 in
        --skip-upload|-s)
            export SKIP_DOCKER_UPLOAD=1
            shift
            ;;
        --gremlin-transaction-log|-gt)
            if [ -n "$2" ]; then
                GREMLIN_TRANSACTION_LOG_FILE="$2"
            fi
            shift 2
            ;;
        --with-tsan|-t)
            BUILD_CONFIG="${BUILD_CONFIG}-tsan"
            shift
            ;;
        --no-prompt|-np)
            SKIP_PROMPT=1
            shift
            ;;
        *)
            echo "Unknown argument: $1"
            exit 1
            ;;
    esac
done

handle_transaction_log() {
    if [ -z "$GREMLIN_TRANSACTION_LOG_FILE" ]; then
        return 0
    fi
    
    # Check if this is a Google Cloud Storage path
    if [[ "$GREMLIN_TRANSACTION_LOG_FILE" == gs://* ]]; then
        echo "Downloading transaction log from Google Cloud Storage: $GREMLIN_TRANSACTION_LOG_FILE"
        filename=$(basename "$GREMLIN_TRANSACTION_LOG_FILE")
        # Authenticate with gcloud if we have a service account key, which is the case when running in the CI container
        if [ -n "$CLOUDSDK_AUTH_CREDENTIAL_FILE_OVERRIDE" ]; then
            echo "Authenticating with gcloud using service account key..."
            gcloud auth activate-service-account --key-file="$CLOUDSDK_AUTH_CREDENTIAL_FILE_OVERRIDE"
        fi
        # Download the file
        if gsutil cp "$GREMLIN_TRANSACTION_LOG_FILE" "./$filename"; then
            GREMLIN_TRANSACTION_LOG_FILE="./$filename"
            echo "Successfully downloaded transaction log: $GREMLIN_TRANSACTION_LOG_FILE"
        else
            echo "Error: Failed to download transaction log from $GREMLIN_TRANSACTION_LOG_FILE"
            exit 1
        fi
    else
        # It's a local file path - validate it exists
        if [ ! -f "$GREMLIN_TRANSACTION_LOG_FILE" ]; then
            echo "Error: Gremlin transaction log file '$GREMLIN_TRANSACTION_LOG_FILE' does not exist"
            exit 1
        fi
        echo "Using local transaction log file: $GREMLIN_TRANSACTION_LOG_FILE"
    fi
}

# Process the transaction log file (download from GCS if needed)
handle_transaction_log

IMAGE_VERSION="$(createBuildVersion)-${BUILD_CONFIG:-}"
ARTIFACTS_HOST="us-central1-docker.pkg.dev"
ANTITHESIS_REGISTRY="$ARTIFACTS_HOST/molten-verve-216720/improbable-repository"
export SOMNIA_IMAGE="$ANTITHESIS_REGISTRY/somnia:$IMAGE_VERSION"
export SENTINEL_IMAGE="$ANTITHESIS_REGISTRY/somnia-sentinel:$IMAGE_VERSION"

# Stage the somnia binaries
export SOMNIA_STAGE_DIR="$(mktemp -d)"

export SOMNIA_BUILD_CONFIG=$BUILD_CONFIG
export INCLUDE_TEST_USER_SET=1
./ci/docker/binaries/stage-somnia.sh "$SOMNIA_STAGE_DIR" "$IMAGE_VERSION"

# Set the somnia root path to the dynamic directory
export SOMNIA_ROOT_PATH="$SOMNIA_STAGE_DIR/dynamic"

# Build and push the somnia image to the antithesis registry as it will be used by the configuration docker image.
with_antithesis_auth ./ci/docker/runtime/build-and-push.sh "somnia" "$SOMNIA_STAGE_DIR" "$IMAGE_VERSION" "$ANTITHESIS_REGISTRY"

# Build and push the sentinel image
echo "Building and pushing sentinel image: $SENTINEL_IMAGE"
with_antithesis_auth ./ci/docker/antithesis/sentinel/build-and-push-sentinel.sh "$IMAGE_VERSION"

# Build and push the configuration docker image
CONFIG_STAGE_DIR="$(mktemp -d)"

# Generate compose configuration
./ci/docker/antithesis/generate-compose.sh "$NUM_NODES" "$SOMNIA_IMAGE" "$CONFIG_STAGE_DIR" "$GREMLIN_TRANSACTION_LOG_FILE"

# Dockerize somnia-config image and make it accessible via both the version tag and the :latest tag
CONFIG_DOCKERFILE="ci/docker/antithesis/Dockerfile"
CONFIG_IMAGE="$ANTITHESIS_REGISTRY/somnia-config"
CONFIG_TAG="$CONFIG_IMAGE:$IMAGE_VERSION"
docker build -t "$CONFIG_IMAGE" -f "$CONFIG_DOCKERFILE" "$CONFIG_STAGE_DIR"
docker tag "$CONFIG_IMAGE" "$CONFIG_TAG"

if [ -z "$SKIP_DOCKER_UPLOAD" ]; then
    # Push the latest tag
    with_antithesis_auth docker push "$CONFIG_IMAGE"             
    # Push the version tag
    with_antithesis_auth docker push "$CONFIG_TAG"
fi

# Clean up
rm -rf "$SOMNIA_STAGE_DIR"
rm -rf "$CONFIG_STAGE_DIR"

echo "Build and push complete for image: $CONFIG_IMAGE:$IMAGE_VERSION"

# Output the image version to GitHub Actions if running in GitHub Actions
if [ -n "$GITHUB_OUTPUT" ]; then
  echo "config_image=$CONFIG_TAG" >> $GITHUB_OUTPUT
  echo "service_images=$SOMNIA_IMAGE;$SENTINEL_IMAGE" >> $GITHUB_OUTPUT
  echo "Outputting config_image=$CONFIG_TAG to GITHUB_OUTPUT"
  echo "Outputting service_images=$SOMNIA_IMAGE;$SENTINEL_IMAGE to GITHUB_OUTPUT"
fi

# Prompt user to run the configuration locally
if [ $SKIP_PROMPT -eq 0 ]; then
    read -p "Do you want to run the configuration locally? (y/n): " RUN_LOCALLY
    if [[ "$RUN_LOCALLY" =~ ^[Yy]$ ]]; then
        echo "Running configuration locally..."
        ./ci/docker/antithesis/run-config.sh "$CONFIG_IMAGE:$IMAGE_VERSION"
    fi
fi

echo "To run the configuration locally later, use:"
echo "./ci/docker/antithesis/run-config.sh $CONFIG_IMAGE:$IMAGE_VERSION"
