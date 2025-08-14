#!/usr/bin/env bash
set -e -x

# Generates somnia-config image containing a docker-compose.yaml file for the given number of nodes using the given somnia image along with the volumes directory for each node.
#
# Usage:
#   ./generate-compose.sh <num_nodes> <somnia_image> <output_dir>
#
# Arguments:
#   num_nodes: The number of nodes to generate a configuration for
#   somnia_image: The Docker image to use for the nodes
#   output_dir: The directory to output the generated files to
#
# Example:
#   ./generate-compose.sh 4 us-central1-docker.pkg.dev/repo/somnia:latest ./config

NUM_NODES="${1:-4}"
SOMNIA_IMAGE="${2}"
STAGE_DIR="${3}"
GREMLIN_TRANSACTION_LOG_FILE="${4}"
export SOMNIA_PARAMETERS_PRESET="local"

# Verify the image exists
if ! docker image inspect "${SOMNIA_IMAGE}" >/dev/null 2>&1; then
    echo "Error: Docker image ${SOMNIA_IMAGE} not found"
    exit 1
fi

# Create the volumes directory
VOLUMES_DIR="$STAGE_DIR/volumes"
mkdir -p "$VOLUMES_DIR"

# Create a shared directory for files that are used by all nodes.
SHARED_DIR="$STAGE_DIR/shared"
mkdir -p "$SHARED_DIR"

# Copy the start-node script
cp "$(pwd)/ci/docker/antithesis/start-node.sh" "$SHARED_DIR/start-node.sh"

SOMNIA_BIN="$SOMNIA_ROOT_PATH/somnia"
if [[ "${SOMNIA_BUILD_CONFIG:-}" == *"tsan"* ]]; then
    # Disable TSAN bug reporting when using the binary for generating the genesis block.
    export TSAN_OPTIONS="report_bugs=0 flush_memory_ms=1000"
fi

# Define parameters
export CHAIN_ID=0x000000000000000000000000000000000000000000000000000000000000c488
export LEDGER_BLOCKS_PER_EPOCH=100
export NUM_NODES=$NUM_NODES
export NUM_TEST_ACCOUNTS=10000
export SOMNIA_PARAMETERS_PRESET="local"

# Copy test_user_set.bin to shared directory
cp "test_user_set.bin" "$SHARED_DIR/test_user_set.bin"

# Generate the volumes for each node locally.
for (( i=0; i<NUM_NODES; i++ )); do
    # Create data directory for each node
    mkdir -p "$VOLUMES_DIR/node_${i}/data"
done

# Generate docker-compose file in the stage directory
COMPOSE_FILE="$STAGE_DIR/docker-compose.yaml"
NODE_TEMPLATE_FILE="$(pwd)/ci/docker/antithesis/templates/node.yaml.template"
GREMLIN_TEMPLATE_FILE="$(pwd)/ci/docker/antithesis/templates/gremlin.yaml.template"
SENTINEL_TEMPLATE_FILE="$(pwd)/ci/docker/antithesis/templates/sentinel.yaml.template"

# Initialize clean compose file with header
cat > "$COMPOSE_FILE" <<EOF
services:
EOF

# Base ports configuration
PROTOCOL_PORT=9500
DATA_PORT=7500
API_HTTP_PORT=6500
API_WS_PORT=6000
METRICS_PORT=8500

# Generate service entries for each node
for (( i=0; i<NUM_NODES; i++ )); do
    # Export all required variables for template substitution
    export NODE_INDEX=$i
    export PROTOCOL_PORT=$PROTOCOL_PORT
    export DATA_PORT=$DATA_PORT
    export API_HTTP_PORT=$API_HTTP_PORT
    export API_WS_PORT=$API_WS_PORT
    export METRICS_PORT=$METRICS_PORT
    export SEED_PEER_ADDRESS=$(cat "$VOLUMES_DIR/node_0/address.json")
    export SEED_PEER_HOSTNAME="somnia-node-0"
    export SEED_PEER_PROTOCOL_PORT=$PROTOCOL_PORT
    export SEED_PEER_DATA_PORT=$DATA_PORT
    
    # Remove the services header from the template before substituting
    sed '/^services:/d' "$NODE_TEMPLATE_FILE" | envsubst >> "$COMPOSE_FILE"
done

if [ -n "$GREMLIN_TRANSACTION_LOG_FILE" ]; then
    # Copy test_user_set.bin once to a shared location
    cp "test_user_set.bin" "$SHARED_DIR/test_user_set.bin"

    # Verify the gremlin transaction log file exists
    if [ -n "$GREMLIN_TRANSACTION_LOG_FILE" ] && [ ! -f "$GREMLIN_TRANSACTION_LOG_FILE" ]; then
        echo "Error: Gremlin transaction log file ${GREMLIN_TRANSACTION_LOG_FILE} not found"
        exit 1
    fi

    # Copy the gremlin transaction log file to the shared location
    cp "$GREMLIN_TRANSACTION_LOG_FILE" "$SHARED_DIR/gremlin_transaction_log.bin"

    # Add the gremlin volumes and services
    for (( i=0; i<NUM_NODES; i++ )); do
        # Create the gremlin volumes directory
        mkdir -p "$STAGE_DIR/volumes/gremlin_${i}/data"

        # Export all required variables for template substitution
        export GREMLIN_INDEX=$i
        export RPC_WEBSOCKET_URL="ws://somnia-node-${i}:$API_WS_PORT"
        export TEST_USER_SET_PATH="test_user_set.bin"
        export TRANSACTION_LOG_FILE="gremlin_transaction_log.bin"
        export TEST_USER_SET_NUM_USERS=$(((NUM_TEST_ACCOUNTS - NUM_NODES) / NUM_NODES))
        export TEST_USER_SET_START_INDEX=$((NUM_NODES + (GREMLIN_INDEX * TEST_USER_SET_NUM_USERS)))
        export LOG_INFO_INTERVAL_SECONDS=20
        
        # Remove the services header from the template before substituting
        sed '/^services:/d' "$GREMLIN_TEMPLATE_FILE" | envsubst >> "$COMPOSE_FILE"
    done
fi

# Prepare the sentinel service
SENTINEL_VOLUME_PATH="$(pwd)/ci/docker/antithesis/sentinel"

mkdir -p "$STAGE_DIR/volumes/sentinel"
cp "$SENTINEL_VOLUME_PATH/sentinel.py" "$STAGE_DIR/volumes/sentinel/sentinel.py"

# Build a list of node URLs for the sentinel
NODE_URLS=""
for (( i=0; i<NUM_NODES; i++ )); do
    if [ -z "$NODE_URLS" ]; then
        NODE_URLS="\"http://somnia-node-${i}:$API_HTTP_PORT\""
    else
        NODE_URLS="${NODE_URLS}, \"http://somnia-node-${i}:$API_HTTP_PORT\""
    fi
done

# Set sentinel configuration variables
export NUM_NODES=$NUM_NODES
export NODE_URLS=$NODE_URLS
export SENTINEL_CHECK_INTERVAL=10
export SENTINEL_STALL_THRESHOLD=600
export SENTINEL_STARTUP_GRACE_PERIOD=300
export SENTINEL_DEPENDS_ON=$(for (( i=0; i<NUM_NODES; i++ )); do echo "      - somnia-node-${i}"; done)

# Add the sentinel service to the docker-compose file using the template
sed '/^services:/d' "$SENTINEL_TEMPLATE_FILE" | envsubst >> "$COMPOSE_FILE"

# Add network configuration
cat >> "$COMPOSE_FILE" <<EOF

networks:
  somnia-net:
    driver: bridge
    name: somnia-network
EOF