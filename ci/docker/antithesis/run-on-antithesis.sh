#!/usr/bin/env bash
set -e
source "ci/docker/antithesis/auth-helper.sh"

# Runs a given docker image tag on the Antithesis simulated environment
#
# Usage:
#   ./ci/docker/antithesis/run-on-antithesis.sh <docker-image-tag> [--recepient-emails|-r] [--duration|-d] [--description|-desc]
#   
# Arguments:
#   docker-image-tag: The tag of the docker image to run on Antithesis
#   --recepient-emails|-r: The emails of the recepients to receive the test report of the deployment, separated by ";"
#   --duration|-d: The duration of the deployment to Antithesis in hours
#   --description|-desc: A description of the deployment (default: "somnia")
#
# Example:
#   ./ci/docker/antithesis/run-on-antithesis.sh somnia-116b2a2863a9c74-antithesis -r "test@test.com;test2@test.com" -d 0.5 --description "Nightly test run"

RECEPIENT_EMAILS=""
DURATION_HOURS="0.5"
DOCKER_IMAGE_TAG=""
IMAGE_REGISTRY="us-central1-docker.pkg.dev/molten-verve-216720/improbable-repository"
DESCRIPTION="somnia"

# Get credentials from Google Cloud Secret Manager
echo -n "Fetching Antithesis API credentials... "
if ! CREDENTIALS=$(gcloud secrets versions access latest --secret=antithesis-api-creds 2>/dev/null); then
    echo "❌"
    echo "Error: Failed to fetch Antithesis API credentials from Google Cloud Secret Manager"
    echo "Please ensure you have:"
    echo "  1. The Google Cloud SDK installed"
    echo "  2. Proper authentication (gcloud auth login)"
    echo "  3. Access to the antithesis-API-creds secret"
    exit 1
fi
echo "✅"

# Parse command line arguments
while [[ $# -gt 0 ]]; do
    case $1 in
        --recepient-emails|-r)
            RECEPIENT_EMAILS="$2"
            shift 2
            ;;
        --duration|-d)
            DURATION_HOURS="$2"
            shift 2
            ;;
        --description|-desc)
            DESCRIPTION="$2"
            shift 2
            ;;
        *)
            if [[ -z "${DOCKER_IMAGE_TAG}" ]]; then
                DOCKER_IMAGE_TAG="${1}"
                shift
            else
                echo "Unknown argument: $1"
                exit 1
            fi
            ;;
    esac
done

# Validate required arguments
if [[ -z "${DOCKER_IMAGE_TAG}" ]]; then
    echo "Error: Docker image tag is required"
    echo "Usage: $0 <docker-image-tag> [--recepient-emails|-r] [--duration|-d] [--description|-desc]"
    exit 1
fi

# Validate duration
if (( $(echo "${DURATION_HOURS} < 0.25" | bc -l) )); then
    echo "Error: Duration must be at least 0.25 hours"
    exit 1
fi

# Check if somnia-config image exists
echo -n "Verifying existence of somnia-config image..."
if with_antithesis_auth docker manifest inspect "${IMAGE_REGISTRY}/somnia-config:${DOCKER_IMAGE_TAG}" > /dev/null 2>&1; then
    echo "✅"
else
    echo "❌"
    echo "Error: Could not find somnia-config image in registry:"
    echo "  ${IMAGE_REGISTRY}/somnia-config:${DOCKER_IMAGE_TAG}"
    echo "Please build and push the image first using:"
    echo "  ./ci/docker/antithesis/build-and-push-antithesis.sh"
    exit 1
fi

# Deploy the docker image to Antithesis
echo -n "Deploying to Antithesis..."

# Make the request and capture both response code and body
response=$(curl -u "${CREDENTIALS}" \
-s -w "\n%{http_code}" \
-X POST https://improbable.antithesis.com/api/v1/launch/somnia \
-d "{\"params\": { \"antithesis.description\":\"${DESCRIPTION}\",
    \"custom.duration\":\"${DURATION_HOURS}\",
    \"antithesis.config_image\":\"${IMAGE_REGISTRY}/somnia-config:${DOCKER_IMAGE_TAG}\",
    \"antithesis.images\":\"${IMAGE_REGISTRY}/somnia:${DOCKER_IMAGE_TAG};${IMAGE_REGISTRY}/somnia-sentinel:${DOCKER_IMAGE_TAG}\",
    \"antithesis.report.recipients\":\"${RECEPIENT_EMAILS}\"
    } }")

# Split response into body and status code
response_body=$(echo "$response" | head -n -1)
response_code=$(echo "$response" | tail -n 1)

if (( response_code != 200 )); then
    echo "❌"
    echo "Error: Deployment failed with HTTP status code ${response_code}"
    echo "Response body:"
    echo "$response_body"
    exit 1
fi

echo "✅"
echo "Successfully deployed Somnia to Antithesis 🎉"
echo "  Description: ${DESCRIPTION}"
echo "  Image tag:  ${DOCKER_IMAGE_TAG}"
echo "  Duration:   ${DURATION_HOURS} hours"
echo "  Report to:  ${RECEPIENT_EMAILS}"


