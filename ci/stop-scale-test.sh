#!/usr/bin/env bash

set -e -x

cd "$(dirname "$0")/.."

# Connect to the first cluster.
gcloud container clusters get-credentials som-dev-eu --region europe-west4 --project somnia-devnet-infra

# Remove any helm chart in the default namespace.
helm ls --all --short | xargs -L1 helm uninstall

# Connect to the second cluster.
gcloud container clusters get-credentials som-dev-us --region us-central1 --project somnia-devnet-infra

# Remove any helm chart in the default namespace.
helm ls --all --short | xargs -L1 helm uninstall
