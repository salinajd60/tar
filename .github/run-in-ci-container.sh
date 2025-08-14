#!/bin/bash

# This script is ran on the host agent, and launches the script arguments in the CI docker container.
set -e -x

# Allow docker containers to themselves launch docker containers. 
sudo chmod 666 /var/run/docker.sock

# Save the gcloud access key to a file.
KEY_DIR=$(mktemp -d)
echo "$GCLOUD_SERVICE_ACCOUNT_KEY" > "$KEY_DIR/gcloud_key.json"

# Export any BUILD_* variables into a temporary env-file that Docker can read.
# Using a real file avoids the /dev/fd/N path created by process-substitution,
# which gets closed (O_CLOEXEC) before `docker` can reopen it.
BUILD_ENV_FILE=$(mktemp)
env | grep '^BUILD_' > "$BUILD_ENV_FILE" || true

# Setup the shared cache directory.
mkdir -p /home/runner/.cache
ls -lah /home/runner/.cache

# Then run the CI docker image.
docker_args=(
  -v /home/runner/.cache:/host_cache
  -v /home/runner/.docker:/host_docker
  -v /var/run/docker.sock:/var/run/docker.sock
  -v "$PWD":/srv                                                           
  -v "$KEY_DIR":/keys                                                          
  -e USER_ID="$UID"                                                     # Ensure files created inside the container map to the host runner user
  -e CLOUDSDK_AUTH_CREDENTIAL_FILE_OVERRIDE=/keys/gcloud_key.json       # Tell gcloud to use the mounted service-account key
  ${GITHUB_OUTPUT:+-v "$GITHUB_OUTPUT":/tmp/github_output}              # Mount GitHub Actions output file into /tmp (if provided)
  ${GITHUB_OUTPUT:+-e GITHUB_OUTPUT=/tmp/github_output}                 # Propagate env var so scripts write to the mounted file
  -w /srv                                                               # Make /srv (the repo) the working directory inside the container
  -e BUILD_CI=1                                                         # Flag to let scripts know they are running in CI
  --env-file "$BUILD_ENV_FILE"                                         # Forward any BUILD_* host variables into the container
)
docker run "${docker_args[@]}" "$CI_IMAGE" /srv/.github/ci-container-entrypoint.sh "$@"
