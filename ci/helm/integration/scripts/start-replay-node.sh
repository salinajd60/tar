#! /usr/bin/env bash
set -e -u -x

# Terminate any running command when the script gets terminated.
trap "trap - SIGTERM && kill -- -$$" SIGTERM 

# Get the current block number in the live chain.
CURRENT_BLOCK_NUMBER=$(curl -s --data '{"jsonrpc":"2.0","method":"eth_blockNumber","params":[],"id":1}' http://dream-rpc.somnia.network \
  | jq -r '.result' \
  | xargs printf "%d\n")

echo "Running archival node until block $CURRENT_BLOCK_NUMBER"

# Create a log file.
LOG_FILE="replay-node-$(date +%Y%m%d_%H%M%S).log"

# Allow failure of the node in this script.
set +e

# Run an archival node until this block is reached. The node will only exit 0 if it reaches this block
# successfully. This checks every block hash against the live devnet. If this build comes to a different hash,
# the node will exit with exit code 1, failing this test.
/files/somnia node \
  --local-parameters.seed-peer.hostname peer-0.infra.testnet.somnia.network \
  --local-parameters.seed-peer.peer-address 0xdacb89974980ae907e5fd39d78f3376178ee811a \
  --local-parameters.bootstrap-parameters.no-history-gaps true \
  --local-parameters.consensus-manager-heartbeat-interval 100 \
  --local-parameters.stop-at-block-number $CURRENT_BLOCK_NUMBER \
  --local-parameters.metrics-port 9004 \
  --log-file $LOG_FILE \
  --verbose &
node_pid=$!
wait $node_pid

# Save the exit code.
NODE_EXIT_CODE="$?"
echo "Replay node exited with $NODE_EXIT_CODE"

# Reset stop on error.
set -e

# Upload the log file to gcloud.
gcloud storage cp $LOG_FILE "gs://somnia-test-assets/test_results/replay/$LOG_FILE"
GCLOUD_LOG_URL="https://console.cloud.google.com/storage/browser/_details/somnia-test-assets/test_results/replay/$LOG_FILE"

# Post to Slack if there was an error.
if [ $NODE_EXIT_CODE -ne 0 ]; then

    curl -X POST -H 'Content-Type: application/json' \
      https://hooks.slack.com/services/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 \
      --data "{\"text\": \"Replay test exited with $NODE_EXIT_CODE. Log file at $GCLOUD_LOG_URL.\"}"

fi
