#!/usr/bin/env bash

set -e -x

# This script will run an instance of `somnia node` as a Kubernetes job in `somnia-dev`, with a build built
# from your local repo. It just uses the local temporary storage, and is configured to automatically die
# after six hours (can be changed in TTL_SECONDS).
#
# This script intentionally only allows one job at a time (by using a fixed name). This is intentional to bound
# the extra resources by this script (in terms of $), but we can re-assess if we have contention.
#
# You can pass extra CLI args to this script which get forwarded to the node, for example:
#
# ./ci/run-cloud-node.sh \
#   --local-parameters.prism-parameters.enable-compiler true \
#   --local-parameters.bootstrap-explicit-starting-block-hash "0xc1bb6d172b1f79353e3ba4d6febae2252b01c3dc5580c0b5895660352d7e4bd0"

# Set a timeout in seconds.
TTL_SECONDS=21600

# Set the scratch volume size.
SCRATCH_VOLUME_SIZE=${SCRATCH_VOLUME_SIZE:-100Gi}

# Work from the project directory.
cd "$(dirname "$0")/.."
source "ci/includes/common.sh"

# Build and upload a docker image.
IMAGE_VERSION="$(createBuildVersion)"
# Override the Somnia build version to something static so that a no-op reupload is an identical
# binary.
export OVERRIDE_SOMNIA_BUILD_VERSION="somnia-cloud-test"
./ci/docker/binaries/build-and-push-somnia.sh $IMAGE_VERSION

# Create a job node
JOB_NAME="cloud-node"
NAMESPACE="default"

# Create the job YAML
YAML_FILE="$(mktemp -d)/job.yaml"
cat <<EOF > $YAML_FILE
apiVersion: batch/v1
kind: Job
metadata:
  name: ${JOB_NAME}
  namespace: ${NAMESPACE}
  labels:
    app: cloud-node
spec:
  activeDeadlineSeconds: ${TTL_SECONDS}
  ttlSecondsAfterFinished: 5
  backoffLimit: 0
  template:
    spec:
      affinity:
        podAntiAffinity:
          requiredDuringSchedulingIgnoredDuringExecution:
          - labelSelector:
              matchExpressions:
              - key: app
                operator: In
                values:
                # Ensure we don't run on the same node as a nightly job.
                - arc-runner
                # Ensure we don't run on the same node as another cloud node.
                - cloud-node
            topologyKey: kubernetes.io/hostname
            # Ensure that we match across all namespaces.
            namespaceSelector: {}
      # Allow these pods onto the somnia node pool
      tolerations:
      - key: somnia
        operator: Equal
        value: node
        effect: NoSchedule
      - key: startup-taint.cluster-autoscaler.kubernetes.io/node-setup
        operator: Equal
        value: value
        effect: NoSchedule
      nodeSelector:
        cloud.google.com/gke-nodepool: validator-pool

      containers:
      - name: node

        # Support debugging
        securityContext:
          privileged: true
          capabilities:
            add:
            - SYS_PTRACE
            - SYS_ADMIN

        # Allow API access.
        ports:
          - name: apihttp
            protocol: TCP
            containerPort: 9002
            hostPort: 9002
          - name: apiws
            protocol: TCP
            containerPort: 9003
            hostPort: 9003
          - name: protocol
            protocol: TCP
            containerPort: 9000
            hostPort: 9000
          - name: data
            protocol: TCP
            containerPort: 9001
            hostPort: 9001

        image: europe-docker.pkg.dev/somnia-global-infra/containers/somnia:$IMAGE_VERSION
        command: ["/bin/bash"]
        args:
          - -c
          - |
            ln -s /scratch/node.log /tmp/node.log &&
            /files/somnia node \
            --local-parameters.seed-peer.hostname peer-0.infra.testnet.somnia.network \
            --local-parameters.seed-peer.peer-address 0xdacb89974980ae907e5fd39d78f3376178ee811a \
            --local-parameters.storage-database-directory /scratch/storage \
            --local-parameters.metrics-node-id $JOB_NAME \
            --log-file /scratch/node.log \
            --verbose \
            $@
            # Sleep forever if the node exits, as it is due to a crash. The job will still expire after the TTL
            sleep infinity

        volumeMounts:
          - mountPath: "/scratch"
            name: scratch

      volumes:
        - name: scratch
          ephemeral:
            volumeClaimTemplate:
              metadata:
                labels:
                  type: scratch-${JOB_NAME}
              spec:
                accessModes: [ "ReadWriteOnce" ]
                storageClassName: scratch
                resources:
                  requests:
                    storage: ${SCRATCH_VOLUME_SIZE}

      restartPolicy: Never
EOF

# Connect to the dev cluster.
gcloud container clusters get-credentials som-dev-eu --region europe-west4 --project somnia-devnet-infra

# Apply the job
kubectl apply -f $YAML_FILE

echo "Deployed job '${JOB_NAME}'. Delete with "kubectl delete job ${JOB_NAME}""
