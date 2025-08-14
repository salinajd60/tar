#!/usr/bin/env bash

# Exit immediately if a command exits with a non-zero status
set -e
# Treat unset variables as an error and exit immediately
set -u
# If a command in a pipeline fails, the entire pipeline fails
set -o pipefail

# Configurable variables with safe defaults
declare -r PUSHGATEWAY_URL="${PUSHGATEWAY_URL:-http://localhost:9091}"
declare -r EXPIRATION_SECONDS="${EXPIRATION_SECONDS:-70}" # Default expiration: 70 seconds
declare -r CLEAN_INTERVAL="${CLEAN_INTERVAL:-10}"         # Default interval: 10 seconds
declare KEEP_RUNNING=true

# Function to handle termination signals
sigterm() {
  echo "[INFO] Received SIGTERM, stopping"
  KEEP_RUNNING=false
}

# Trap SIGTERM signal
trap sigterm SIGTERM

info() {
  local message="${1:-}"
  [[ -n "$message" ]] && echo "[INFO] $message"
}

# Function to print error messages
error() {
  local message="${1:-Unknown error}"
  echo "[ERROR] $message" >&2
}

# Function to clean stale metrics
clean_stale_metrics() {
  info "Starting cleanup process"
  local metrics_json now stale_jobs

  # Fetch metrics in JSON format from the Pushgateway
  if ! metrics_json=$(curl -sSf "${PUSHGATEWAY_URL}/api/v1/metrics"); then
    error "Failed to fetch metrics from ${PUSHGATEWAY_URL}"
    return 1
  fi

  # Get the current time in seconds
  now=$(date +%s)

  # Find stale jobs using jq
  if ! stale_jobs=$(echo "$metrics_json" | jq -c --arg now "$now" --arg expiration "$EXPIRATION_SECONDS" '
    .data | map(.push_time_seconds) | map(select((.time_stamp | .[0:19] +"Z" | fromdateiso8601) < ($now | tonumber) - ($expiration | tonumber))) | map(.metrics[].labels) | .[]
  '); then
    error "Failed to process metrics"
    return 1
  fi

  # No stale jobs found
  if [[ -z "$stale_jobs" ]]; then
      info "No stale jobs found"
      return 0
  fi

  # Delete stale jobs
  while IFS= read -r stale_job; do
    if [[ -z "$stale_job" ]]; then
      error "Encountered empty stale job, skipping"
      continue
    fi

    local job instance
    job=$(echo "$stale_job" | jq -r '.job')
    instance=$(echo "$stale_job" | jq -r '.instance')

    info "Deleting job: $job for instance: $instance"
    if curl -sSf -X DELETE "${PUSHGATEWAY_URL}/metrics/job/${job}/instance/${instance}"; then
      info "Deleted job: $job for instance: $instance"
    else
      error "Failed to delete job: $job for instance: $instance"
    fi
  done <<< "$stale_jobs"

  info "Cleanup process completed"
}

info "Starting Pushgateway cleaner"
while $KEEP_RUNNING; do
  if ! clean_stale_metrics; then
    error "Cleanup process encountered issues"
  fi
  sleep "$CLEAN_INTERVAL"
done

info "Pushgateway cleaner stopped"
