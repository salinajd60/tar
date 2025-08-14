#!/bin/bash

set -eoux pipefail
cd "$(dirname "$0")/../.."

# Connect to dev cluster
gcloud container clusters get-credentials som-dev-eu --region europe-west4 --project somnia-devnet-infra

# Uninstall helm chart.
helm uninstall geth
