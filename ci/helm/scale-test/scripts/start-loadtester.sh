#! /usr/bin/env bash
set -e -x

# Setup the node's socket memory.
echo "4096    6291456  6291456" > /proc/sys/net/ipv4/tcp_rmem
cat /proc/sys/net/ipv4/tcp_rmem
echo "4096    6291456  6291456" > /proc/sys/net/ipv4/tcp_wmem 
cat /proc/sys/net/ipv4/tcp_wmem 
echo 0 > /proc/sys/kernel/kptr_restrict

# Sample memory allocations.
export SOMNIA_SAMPLE_MEMORY_ALLOCATIONS=1

# Pull out our validator index.
validator_index=$VALIDATOR_INDEX

# Get the IP of our peer we should try and connect to.
node_service="$RELEASE_NAME-nodes-$validator_index.default.svc.cluster.local"
node_hostname=$(host $node_service | awk '{print $4}')
echo "Node hostname ${node_hostname}"

function nodeIsReady {
  output=$(curl --max-time 5 -X POST --data '{"jsonrpc":"2.0","method":"somnia_isReady","params":[],"id":1}' $node_hostname:$NODE_API_HTTP_PORT)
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
  sleep 5
done

# And then start the load tester.
echo "Starting load tester $validator_index"
/files/somnia test load-tester \
      --validator-index $validator_index \
      --num-validators $NUM_VALIDATORS \
      --test-user-set-path "/files/data/test_user_set.bin" \
      --rpc-websocket-url "ws://${node_hostname}:${NODE_API_WEBSOCKET_PORT}" \
      --num-generated-transaction-test-accounts $NUM_TEST_ACCOUNTS \
      --num-generated-transactions-per-second $NUM_GENERATED_TRANSACTIONS_PER_SECOND \
      --local-parameters.metrics-port ${METRICS_PORT} \
      --use-bls-flow true \
      2>&1 | tee /tmp/load_tester.log
exit_code="${?}"
echo "Load tester exited with code ${exit_code}."

# And sleep forever, so that the pod does not die and we can diagnose the issue.
sleep infinity

