#!/usr/bin/env bash
set -e

# Helper script to temporarily switch to the antithesis service account to run a a command then restore the original auth state
#
# Usage:
#   source ./ci/docker/antithesis/auth-helper.sh
#   with_antithesis_auth <command> [args...]
#
# Example:
#   with_antithesis_auth docker manifest inspect "some-image:tag"

with_antithesis_auth() {
    # Save current authentication state
    local current_account=$(gcloud config get-value account)
    local current_project=$(gcloud config get-value project)
    local env_credential_override=$CLOUDSDK_AUTH_CREDENTIAL_FILE_OVERRIDE
    
    # Switch to the antithesis service account
    gcloud auth activate-service-account --key-file=<(gcloud secrets versions access latest --project=somnia-global-infra --secret=antithesis-service-account)
    
    # Temporarily unset the environment variable if it exists as it will override the service account we just activated
    if [[ -n "$env_credential_override" ]]; then
        unset CLOUDSDK_AUTH_CREDENTIAL_FILE_OVERRIDE
    fi

    # Execute the command
    "$@"
    local exit_code=$?
    
    # Restore previous authentication state
    if [[ -n "$current_account" ]]; then
        gcloud config set account "$current_account"
    fi
    if [[ -n "$current_project" ]]; then
        gcloud config set project "$current_project"
    fi
    if [[ -n "$env_credential_override" ]]; then
        export CLOUDSDK_AUTH_CREDENTIAL_FILE_OVERRIDE="$env_credential_override"
    fi

    echo "Restored previous authentication state with account: $current_account in project $current_project and env credential override: $env_credential_override"
    
    return $exit_code
}