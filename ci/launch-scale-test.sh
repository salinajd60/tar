#!/usr/bin/env bash

set -e -x

# Work from the project directory.
cd "$(dirname "$0")/.."
source "ci/includes/common.sh"

# Pull out the parameters.
NUM_NODES="${1?"4"}"
MULTI_CLUSTER="${2?"false"}"
NUM_TEST_ACCOUNTS=100000

# Choose a random release name.
RELEASE_NAME="somnia-test-$RANDOM"
CLUSTER_PROJECT_ID="somnia-devnet-infra"
VALIDATOR_NODE_POOL="validator-pool" # either "validator-pool" or "validator-highmem-pool"

# Use the scale test bazel config.
export SOMNIA_BUILD_CONFIG="release"

# Calculate the nodes per cluster.
NUM_NODES_PER_CLUSTER=$(($NUM_NODES / 2))
if [ "$MULTI_CLUSTER" != "true" ]; then
  NUM_NODES_PER_CLUSTER="$NUM_NODES"
fi

# Include the test user set in the uploaded image.
export INCLUDE_TEST_USER_SET=1

# Override the Somnia build version to something static so that a no-op reupload is an identical
# binary.
export OVERRIDE_SOMNIA_BUILD_VERSION="somnia-scale-test"

# Then upload the docker image.
IMAGE_VERSION="$(createScaleTestVersion)"
./ci/docker/binaries/build-and-push-somnia.sh $IMAGE_VERSION

# And then deploy the scale test helm chart.
function deployHelmChart {
    cluster_name=$1
    region=$2
    shift
    shift
    extra_helm_params=("$@")

    if [ "$MULTI_CLUSTER" == "true" ]; then
        extra_helm_params+=(--set "useExternalIp=true")
    fi

    pushd "ci/helm/scale-test"

        # Connect to the first cluster.
        gcloud container clusters get-credentials $cluster_name --region $region --project $CLUSTER_PROJECT_ID

        # Check to see if any scale test already exists in this cluster.
        if [[ $(helm ls --all --short) ]]; then
            echo "There is already a release $(helm ls --all --short) in this cluster. Aborting."
            exit 1
        fi

        # Install the chart in the cluster.
        helm install "${RELEASE_NAME}" . \
            --set "imageTag=${IMAGE_VERSION}" \
            --set "numNodes=${NUM_NODES_PER_CLUSTER}" \
            --set "totalNumValidators=${NUM_NODES}" \
            --set "numTestAccounts=${NUM_TEST_ACCOUNTS}" \
            "${extra_helm_params[@]}"

        # Set the maximum number of nodes to be what we are using for the scale test, to avoid any
        # over-provisioning.
        gcloud container clusters update $cluster_name \
            --project $CLUSTER_PROJECT_ID \
            --region=$region \
            --enable-autoscaling \
            --node-pool=$VALIDATOR_NODE_POOL \
            --min-nodes=0 \
            --max-nodes=$NUM_NODES_PER_CLUSTER

        # And then resize the validator node pool to the correct size.
        gcloud container clusters resize $cluster_name \
            --region $region \
            --project $CLUSTER_PROJECT_ID \
            --node-pool $VALIDATOR_NODE_POOL \
            --num-nodes $NUM_NODES_PER_CLUSTER \
            --quiet

    popd
}

# Deploy the first cluster.
first_helm_parameters=()
deployHelmChart som-dev-eu europe-west4 "${first_helm_parameters[@]}"

if [ "$MULTI_CLUSTER" != "true" ]; then
    exit 0
fi

# Get the primary pod name.
sleep 2
primary_pod=$(kubectl get pods -o=custom-columns=NAME:.metadata.name,NODE:.spec.nodeName | grep $RELEASE_NAME-nodes-0 | awk '{print $1}')
echo "Primary pod ${primary_pod}"

# Wait for this pod to be ready.
while ! kubectl wait --for=condition=Ready "pod/${primary_pod}"; do
    sleep 1
done

# Get the node which the first replica is running on.
primary_node=$(kubectl get pods -o=custom-columns=NAME:.metadata.name,NODE:.spec.nodeName | grep $RELEASE_NAME-nodes-0 | awk '{print $2}')
# Get the external IP of that node.
primary_ip=$(kubectl get node $primary_node -o=jsonpath='{.status.addresses[?(@.type=="ExternalIP")].address}')

echo "Primary IP of first cluster: $primary_ip"

# Deploy the second cluster.
second_helm_parameters=(
    --set "firstNodeHostname=$primary_ip" \
    --set "firstValidatorIndex=$NUM_NODES_PER_CLUSTER"
)
deployHelmChart som-dev-us us-central1 "${second_helm_parameters[@]}"

echo "Scale test ${RELEASE_NAME} started successfully."
