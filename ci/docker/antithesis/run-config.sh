#!/usr/bin/env bash
set -e -x

# This script runs an Anithesis Somnia configuration from a given Docker image
#
# Usage:
#   ./run-config.sh <somnia-config-docker-image>
#
# Arguments:
#   somnia-config-docker-image: Docker image containing the configuration to run
#
# Example:
#   ./ci/docker/antithesis/run-config.sh us-central1-docker.pkg.dev/molten-verve-216720/improbable-repository/somnia-config:somnia-894e76fff371198-dirty-1739285125-release

if [ $# -lt 1 ]; then
    echo "Usage: $0 <somnia-config-docker-image>"
    exit 1
fi

CONFIG_IMAGE="$1"
WORK_DIR=".artifacts/antithesis-run-config"

if [ -d "$WORK_DIR" ]; then
    rm -rf "$WORK_DIR"
fi

mkdir -p "$WORK_DIR"

echo "Creating temporary container from $CONFIG_IMAGE..."
CONTAINER_ID=$(docker create "$CONFIG_IMAGE")

echo "Extracting configuration to current directory..."
docker cp "$CONTAINER_ID":/ ./"$WORK_DIR"
docker rm "$CONTAINER_ID"

pushd "$WORK_DIR"
    echo "Starting docker compose environment..."
    export DOCKER_USER=$(id -u):$(id -g)
    
    set +x

    # Start containers in detached mode so we can collect logs per service.
    echo "Starting containers in detached mode..."
    docker compose up -d

    # Create a logs directory for per-container log files.
    LOG_DIR="logs"
    mkdir -p "$LOG_DIR"
    
    # Initialize an associative array to store log process IDs.
    declare -A LOG_PIDS

    # Define cleanup function to handle Ctrl+C (SIGINT/SIGTERM).
    cleanup() {
        echo "Caught interrupt. Cleaning up..."
        for pid in "${LOG_PIDS[@]}"; do
            kill "$pid" 2>/dev/null || true
        done
        echo "Taking down the docker compose environment..."
        docker compose down
        popd
        exit 0
    }

    # Trap SIGINT and SIGTERM signals so that cleanup() is called.
    trap cleanup SIGINT SIGTERM

    echo "Setting up per-service log collection..."
    services=$(docker compose ps --services)
    for service in $services; do
        echo "Capturing logs for service: $service in $WORK_DIR/$LOG_DIR/${service}.log"
        # Redirect logs of each service to a separate file.
        docker compose logs -f "$service" > "$LOG_DIR/${service}.log" 2>&1 &
        LOG_PIDS[$service]=$!
    done

    # Wait until no container is running.
    echo "Waiting for containers to stop..."
    while true; do
        running=$(docker compose ps --filter "status=running" --services)
        if [ -z "$running" ]; then
            echo "All containers have stopped."
            break
        fi
        sleep 1
    done

    echo "Stopping log collection processes..."
    # Kill any remaining background log processes.
    for pid in "${LOG_PIDS[@]}"; do
        kill "$pid" 2>/dev/null || true
    done

    echo "Taking down the docker compose environment..."
    docker compose down
popd
