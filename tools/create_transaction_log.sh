#!/usr/bin/env bash

set -e -u -x -o pipefail
cd "$(dirname "$0")/.."

# Create a transaction log on a running local node.
RESPONSE=$(./tools/run_rpc.sh somnia_createTransactionLog)

# And pull out the file path of the created log.
LOG_FILE=$(echo $RESPONSE | jq -r '.result')

# And upload to the gcloud bucket.
gcloud storage cp "$LOG_FILE" gs://somnia-test-assets/transaction_logs

echo "Uploaded $LOG_FILE to https://console.cloud.google.com/storage/browser/somnia-test-assets/transaction_logs"

