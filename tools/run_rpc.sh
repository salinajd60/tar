#!/usr/bin/env bash

set -e -u -o pipefail

DEFAULT_RPC_URL="http://127.0.0.1:9502"
# Can set the RPC URL with the environment variable 'RPC_URL'
rpc_url="${RPC_URL:-$DEFAULT_RPC_URL}"

method="$1"
# Default to empty params if not provided
params="${2:-[]}"
payload="{\"jsonrpc\":\"2.0\",\"id\":0,\"method\":\"$method\",\"params\":$params}"

set -x

curl \
    -X POST \
    -H "Content-Type: application/json" \
    --data "$payload" \
    --compressed \
    "$rpc_url" | jq .