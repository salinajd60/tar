#!/bin/bash

set -e -x
trap "trap - SIGTERM && kill -- -$$" SIGINT SIGTERM EXIT

cd "$(dirname "$0")/.."

# Set the number of validators.
NUM_VALIDATORS=4
NUM_GENERATED_TEST_ACCOUNTS=10000
NUM_GENERATED_TRANSACTIONS_PER_SECOND="100"
NETWORK_PRESET=${NETWORK_PRESET:-mainnet-small}
echo "Starting $NUM_VALIDATORS validators."

# Remember the script's PID so that we can kill everything if any node dies.
export LOCAL_DEPLOYMENT_PID=$(echo $$)

# Build somnia
bazel build --config release //somnia
export SOMNIA_BIN=bazel-bin/somnia/somnia

# Ensure the test user set exists, which is used to build the genesis state,
# and generate the transactions.
./ci/ensure-test-user-set-exists.sh

if [ -z $NO_GENESIS_CREATION ]; then
    echo "NO_GENESIS_CREATION not set, generating genesis."

    # Delete the storage database for each node, if they exist.
    for ((validator_index = 0 ; validator_index < $NUM_VALIDATORS ; validator_index++ )); do
        storage_database_path="/tmp/somnia_local_depl_$validator_index"
        rm -rf $storage_database_path || true
    done

    # Find the private keys of the genesis validator.
    $SOMNIA_BIN test get-test-user-keys \
        --test-user-set-path test_user_set.bin \
        --test-user-index 0 \
        --output-keys-file /tmp/genesis_keys.json \
        --verbose

    # Run the genesis command, which creates the genesis block. Use the first node's storage database path.
    $SOMNIA_BIN create-genesis-block \
        --test-user-set-path test_user_set.bin \
        --num-test-user-genesis-accounts $(($NUM_VALIDATORS + $NUM_GENERATED_TEST_ACCOUNTS)) \
        --local-parameters.storage-database-directory "/tmp/somnia_local_depl_0" \
        --genesis-validator-key-files /tmp/genesis_keys.json \
        --parameters-preset "$NETWORK_PRESET" \
        --verbose
fi

# Set the base ports for the nodes.
base_protocol_port=9500
base_data_port=7500
base_api_http_port=6500
base_api_websocket_port=6000
base_metrics_port=8500
base_load_tester_metrics_port=8900

function addNodeAsValidator {
    local validator_index=$1
    local rpc_node_hostname=$2

    if [ $validator_index == 0 ]; then
        # Node 0 always starts in the committee
        return
    fi

    until $SOMNIA_BIN test add-test-validator \
        --rpc-websocket-url  $rpc_node_hostname \
        --parameters-preset "$NETWORK_PRESET" \
        --validator-key-file /tmp/keys_${validator_index}.json; do
        echo "Adding the validator failed. Trying again in 5 seconds."
        sleep 5
    done
    echo "${our_hostname} has been successfully added to the validator set."
}

function runNode {
    local validator_index=$1
    local start_time=$2

    # Find the ports that this node will use.
    protocol_port=$(($base_protocol_port + $validator_index))
    data_port=$(($base_data_port + $validator_index))
    api_http_port=$(($base_api_http_port + $validator_index))
    api_websocket_port=$(($base_api_websocket_port + $validator_index))
    metrics_port=$(($base_metrics_port + $validator_index))

    # Find the port of the first node, so that each node can connect to at least one node.
    primary_protocol_port=$base_protocol_port
    primary_data_port=$base_data_port

    # Find the path to the storage database.
    storage_database_path="/tmp/somnia_local_depl_$validator_index"

    # Find the private keys and address which this validator should use.
    $SOMNIA_BIN test get-test-user-keys \
        --test-user-set-path test_user_set.bin \
        --test-user-index $validator_index \
        --output-keys-file /tmp/keys_${validator_index}.json \
        --output-address-file /tmp/address_${validator_index}.json

    # Wait to start the node.
    sleep $start_time

    # Run a background process to add this node address as a validator.
    addNodeAsValidator $validator_index ws://localhost:${base_api_websocket_port} &

    # Start the node.
    echo "Starting validator $validator_index on ports $protocol_port and $data_port"
    $SOMNIA_BIN node \
        --local-parameters.protocol-listen-port $protocol_port \
        --local-parameters.data-listen-port $data_port \
        --local-parameters.api-http-port $api_http_port \
        --local-parameters.api-websocket-port $api_websocket_port \
        --local-parameters.storage-database-directory $storage_database_path \
        --local-parameters.metrics-port $metrics_port \
        --local-parameters.advertised-hostname "127.0.0.1" \
        --local-parameters.seed-peer.protocol-port $primary_protocol_port \
        --local-parameters.seed-peer.data-port $primary_data_port \
        --local-parameters.seed-peer.peer-address $(cat /tmp/address_0.json) \
        --local-parameters.seed-peer.hostname "127.0.0.1" \
        --key-file /tmp/keys_${validator_index}.json \
        --parameters-preset "$NETWORK_PRESET" \
        --verbose || true

    echo "Node exited. Killing local deployment PID $LOCAL_DEPLOYMENT_PID"
    kill $LOCAL_DEPLOYMENT_PID
}

function runLoadTester {
  local validator_index=$1
  local start_time=$2

  # Find the ports for this load tester.
  api_http_port=$(($base_api_http_port + $validator_index))
  api_websocket_port=$(($base_api_websocket_port + $validator_index))
  metrics_port=$(($base_load_tester_metrics_port + $validator_index))

  # Wait to start the load tester.
  sleep $start_time

  function nodeIsReady {
    output=$(curl --max-time 2 -X POST --data '{"jsonrpc":"2.0","method":"somnia_isReady","params":[],"id":1}' http://localhost:$api_http_port)
    if [[ $output == *"true"* ]]; then
        echo "Node is ready"
        return 0
    else
        return 1
    fi
  }

  # Wait for the node server to be ready.
  until nodeIsReady
  do
    echo "Node ping failed. Trying again."
    sleep 2
  done

  # Start the load tester.
  echo "Starting load tester $validator_index"
  $SOMNIA_BIN test load-tester \
      --validator-index $validator_index \
      --test-user-set-path test_user_set.bin \
      --parameters-preset "$NETWORK_PRESET" \
      --num-validators $NUM_VALIDATORS \
      --rpc-websocket-url "ws://127.0.0.1:$api_websocket_port" \
      --local-parameters.metrics-port $metrics_port \
      --use-bls-flow false \
      --num-generated-transaction-test-accounts $NUM_GENERATED_TEST_ACCOUNTS \
      --num-generated-transactions-per-second $NUM_GENERATED_TRANSACTIONS_PER_SECOND
}

# Then start each of the nodes, along with each of the load testers.
for ((validator_index = 0 ; validator_index < $NUM_VALIDATORS ; validator_index++ )); do
    start_time="$validator_index"
    runNode $validator_index $start_time | sed -u "s/^/[N$((validator_index))] /" &
    runLoadTester $validator_index $(($start_time + 5)) | sed -u "s/^/[L$((validator_index))] /"  &
done

wait