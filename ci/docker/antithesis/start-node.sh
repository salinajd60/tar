#! /usr/bin/env bash
set -e

# Pull out our validator index.
validator_index=$VALIDATOR_INDEX
somnia_bin="$SOMNIA_ROOT_PATH/somnia"
keys_file="pvc/keys.json"
storage_db_directory="pvc"
test_user_set_file="data/test_user_set.bin"
num_test_accounts=$NUM_TEST_ACCOUNTS
genesis_exists_marker="pvc/GENESIS_EXISTS"
seed_peer_address_file="pvc/seed_peer_address.txt"

echo "Starting somnia-node-${VALIDATOR_INDEX}"

# Get the private keys which this validator should use.
$somnia_bin test get-test-user-keys \
    --test-user-set-path ${test_user_set_file} \
    --test-user-index $validator_index \
    --output-keys-file ${keys_file}

# Get the address of the first validator.
$somnia_bin test get-test-user-keys \
    --test-user-set-path ${test_user_set_file} \
    --test-user-index 0 \
    --output-address-file ${seed_peer_address_file}
seed_peer_address="$(cat ${seed_peer_address_file})"

# Get the IP of the first peer we should try and connect to.
seed_peer_hostname="$SEED_PEER_HOSTNAME"
echo "Seed peer hostname ${seed_peer_hostname}"

# Define our hostname which other peers can connect to us with.
our_hostname="somnia-node-${validator_index}"

# Create the CLI parameters. These are used for both genesis creation and running the node.
somnia_params=(
  --protocol-parameters.network-id=${CHAIN_ID} \
  --protocol-parameters.chain-id=${CHAIN_ID} \
  --protocol-parameters.ledger-blocks-per-epoch=${LEDGER_BLOCKS_PER_EPOCH} \
  --local-parameters.protocol-listen-port=${PROTOCOL_PORT} \
  --local-parameters.data-listen-port=${DATA_PORT} \
  --local-parameters.api-http-port=${API_HTTP_PORT} \
  --local-parameters.api-websocket-port=${API_WS_PORT} \
  --local-parameters.storage-database-directory=$storage_db_directory \
  --local-parameters.metrics-port=${METRICS_PORT} \
  --local-parameters.advertised-hostname=${our_hostname} \
  --local-parameters.seed-peer.peer-address=$seed_peer_address \
  --local-parameters.seed-peer.hostname=$seed_peer_hostname \
  --local-parameters.seed-peer.protocol-port=${PROTOCOL_PORT} \
  --local-parameters.seed-peer.data-port=${DATA_PORT} \
  # Skip advertised connection check as we are running in a simulated environment.
  --local-parameters.skip-advertised-connection-check=true \
  # Use a one second timeout for bootstrap snapshot archive as we have no internet access.
  --local-parameters.storage-database-local-parameters.archive-timeout=1000 \
  # Reduce log spam of API requests
  --local-parameters.api-parameters.api-long-request-duration=5000 \
  # Disable metrics collection.
  --local-parameters.push-metrics-interval-ms=0 \
  # Set the resource system timeout to 5 seconds as timeouts are expected in chaos.
  --local-parameters.storage-database-local-parameters.protocol-resource-system-parameters.max-request-timeout=5000 \
  # Set these parameters to reduce memory usage.
  --parameters-preset=${SOMNIA_PARAMETERS_PRESET}
)

# Generate the genesis block if we are the first validator and the genesis block does not exist.
if [ "$validator_index" -eq 0 ] && [ ! -f "$genesis_exists_marker" ]; then
  $somnia_bin create-genesis-block \
    "${somnia_params[@]}" \
    --test-user-set-path ${test_user_set_file} \
    --num-test-user-genesis-accounts ${num_test_accounts} \
    --genesis-validator-key-files ${keys_file}

    # Leave a marker so we don't recreate genesis in future.
    touch $genesis_exists_marker
fi

# Run a function in the background which repeatedly makes sure this node is in the validator set,
# until that succeeds.
add_node_to_validator_set() {
  until $somnia_bin test add-test-validator \
    --protocol-parameters.network-id=${CHAIN_ID} \
    --protocol-parameters.chain-id=${CHAIN_ID} \
    --rpc-websocket-url ws://$seed_peer_hostname:${API_WS_PORT} \
    --validator-key-file $keys_file; do
    echo "Adding the validator failed. Trying again in 5 seconds."
    sleep 5
  done
  echo "${our_hostname} has been successfully added to the validator set."
}
add_node_to_validator_set &

somnia_params+=(--key-file "${keys_file}")

# Run the node.
$somnia_bin node "${somnia_params[@]}"
