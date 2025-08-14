#! /usr/bin/env bash
set -e -x

# Setup the node's socket memory.
echo "4096    6291456  6291456" > /proc/sys/net/ipv4/tcp_rmem
cat /proc/sys/net/ipv4/tcp_rmem
echo "4096    6291456  6291456" > /proc/sys/net/ipv4/tcp_wmem 
cat /proc/sys/net/ipv4/tcp_wmem 
echo 0 > /proc/sys/kernel/kptr_restrict

# Use 1GB huge pages.
export SOMNIA_USE_1GB_HUGE_PAGES=1

# Sample memory allocations.
export SOMNIA_SAMPLE_MEMORY_ALLOCATIONS=1

# Pull out our validator index.
validator_index=$VALIDATOR_INDEX

# Get the private keys which this validator should use.
/files/somnia test get-test-user-keys \
    --test-user-set-path /files/data/test_user_set.bin \
    --test-user-index $validator_index \
    --output-keys-file keys.json

# Get the address of the first validator.
/files/somnia test get-test-user-keys \
    --test-user-set-path /files/data/test_user_set.bin \
    --test-user-index 0 \
    --output-address-file first_peer_address.txt
first_node_address="$(cat first_peer_address.txt)"

# Get the IP of the first peer we should try and connect to.
first_peer_hostname="$FIRST_NODE_HOSTNAME"
if [ "$first_peer_hostname" == "unknown" ]; then
  # Use the hostname for the first peer on this cluster.
  first_peer_hostname="$RELEASE_NAME-nodes-0.default.svc.cluster.local"
fi

echo "First peer hostname ${first_peer_hostname}"

# Set the directory for the storage database.
STORAGE_DB_DIRECTORY="/tmp/somnia_storage"
rm -rf $STORAGE_DB_DIRECTORY || true

# Define our hostname which other peers can connect to us with.
our_hostname=${POD_IP}
if [ "$USE_EXTERNAL_IP" = "true" ]; then
  our_hostname=$(curl ifconfig.me)
fi

echo "Our hostname ${our_hostname}"

# Generate ASAN core dumps in case we are running with ASAN.
export ASAN_OPTIONS=abort_on_error=1:disable_coredump=0:unmap_shadow_on_exit=1

GENESIS_HASH_ARGUMENT=""
if [[ "$validator_index" == "0" ]]; then

  # We are the first node. Generate the genesis block, placing it into the storage database.
  /files/somnia create-genesis-block \
      --test-user-set-path /files/data/test_user_set.bin \
      --num-test-user-genesis-accounts $(($NUM_VALIDATORS + $NUM_TEST_ACCOUNTS)) \
      --genesis-validator-key-files "keys.json" \
      --local-parameters.storage-database-directory $STORAGE_DB_DIRECTORY \
      --protocol-parameters.ledger-blocks-per-epoch $LEDGER_BLOCKS_PER_EPOCH

fi

# Run a function in the background which repeatedly makes sure this node is in the validator set,
# until that succeeds.
add_node_to_validator_set() {
  until /files/somnia test add-test-validator \
    --rpc-websocket-url ws://$first_peer_hostname:${API_WEBSOCKET_PORT} \
    --validator-key-file "keys.json"; do
    echo "Adding the validator failed. Trying again in 30 seconds."
    sleep 30
  done
}
add_node_to_validator_set &

# Clear the filesystem cache just before starting the node.
sync
echo 3 > /proc/sys/vm/drop_caches

# No longer exit on error, as we want to sleep if the node crashes.
set +e

echo "Starting validator $validator_index on ports $PROTOCOL_PORT and $DATA_PORT"
/files/somnia node \
    --local-parameters.advertised-hostname $our_hostname \
    --local-parameters.protocol-listen-port ${PROTOCOL_PORT} \
    --local-parameters.data-listen-port ${DATA_PORT} \
    --local-parameters.api-http-port ${API_HTTP_PORT} \
    --local-parameters.api-websocket-port ${API_WEBSOCKET_PORT} \
    --local-parameters.seed-peer.peer-address $first_node_address \
    --local-parameters.seed-peer.hostname $first_peer_hostname \
    --local-parameters.seed-peer.protocol-port ${PROTOCOL_PORT} \
    --local-parameters.seed-peer.data-port ${DATA_PORT} \
    --local-parameters.metrics-port ${METRICS_PORT} \
    --local-parameters.storage-database-directory $STORAGE_DB_DIRECTORY \
    --protocol-parameters.ledger-blocks-per-epoch $LEDGER_BLOCKS_PER_EPOCH \
    --local-parameters.enable-compiler true \
    --local-parameters.compiler-run-in-background false \
    --local-parameters.compiler-use-clang true \
    --key-file "keys.json" \
    --log-file /tmp/node.log
  
exit_code="${?}"
echo "Node exited with code ${exit_code}."

# And sleep forever, so that the pod does not die and we can diagnose the issue.
sleep infinity