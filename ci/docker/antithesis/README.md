# Antithesis Setup for Somnia

This directory contains the configuration and scripts for running Somnia in an Antithesis environment. Antithesis is a testing framework that helps identify and debug complex distributed system issues by running controlled experiments in a simulated environment.

To learn more about how Antithesis works check [Antithesis docs](https://antithesis.com/docs/introduction/how_antithesis_works/)

## Somnia config image

Antithesis requires a docker compose setup of Somnia to be able to run Somnia in its simulated environment.

This docker compose setup is prepared in a scratch image named `somnia-config`.

The `somnia-config` image ontains the `docker-compose.yaml` file along with the shared volumes across the services. Also references the image tags of all the other services which are:

    - `somnia` docker image: An image of the somnia binary that is typically built with the `antithesis` build config.
    - `sentinel` docker image: An image mainly having the `sentinel.py` python script to monitor the network.

In order for antithesis to be able to run a `somnia-config` image, all the images it references must also be uploaded to the `antithesis` docker registry.

See `generate-compose.sh` for how the `docker-compose.yaml` is generated.

For more information about this setup  [Antithesis docs](https://antithesis.com/docs/getting_started/setup/)

## Prerequisites to build and run an Antithesis build

- Access to [somnia-global-infra](https://console.cloud.google.com/welcome?inv=1&invt=Abo8sA&project=somnia-global-infra) GCP project
- [gcloud CLI](https://cloud.google.com/sdk/docs/install)
- [Docker](https://docs.docker.com/engine/install/)
- (Optional) A transaction log file for Gremlin services to replay

### Access to the Antithesis docker registry

- Antithesis provides the credentials for a service account for their docker registry. The credentials should have been uploaded to the [somnia-global-infra](https://console.cloud.google.com/welcome?inv=1&invt=Abo8sA&project=somnia-global-infra) project *GCP Secret Manager* under the name `antithesis-service-account`.
- The supplied scripts in this directory automatically switch to this service account when needed.
- However, you can manually configure `gcloud` CLI to use this service account by running:
    ```bash
    $ gcloud auth activate-service-account --key-file=<(gcloud secrets versions access latest --secret="antithesis-service-account")
    ```

## Building and Running

### 1. Build the Configuration

To build the Antithesis configuration:

```bash
$ ./ci/docker/antithesis/build-and-push-antithesis.sh [options]
```

Options:
- `--skip-upload` or `-s`: Skip uploading images to the registry
- `--gremlin-transaction-log` or `-gt`: Path to transaction log file for Gremlin services
- `--with-tsan` or `-t`: Use ThreadSanitizer build configuration

Example:
```bash
$ ./ci/docker/antithesis/build-and-push-antithesis.sh --gt ./transaction.log -s
```

### 2. Run the Configuration Locally

To run the generated configuration locally:

```bash
$ ./ci/docker/antithesis/run-config.sh <somnia-config-docker-image>
```

Example:
```bash
$ ./ci/docker/antithesis/run-config.sh us-central1-docker.pkg.dev/molten-verve-216720/improbable-repository/somnia-config:somnia-123456789-release
```

### 3. Monitoring the configuration

The `run-config.sh` script extracts the `somnia-config` image to the directory `./artifacts/antithesis-run-config/`

The scripts then composes up the network and captures the logs of all the network components in the `logs/` directory where each container will have its own log file.

The `volumes/` directory will have the storage of each service as it was setup from the `generate-compose.sh`

### 4. Running on Antithesis

To run your configuration to the Antithesis environment:

```bash
$ ./ci/docker/antithesis/run-on-antithesis.sh <docker-image-tag> [options]
```

Arguments:
- `docker-image-tag`: The tag of the docker image to run on Antithesis

Options:
- `--recepient-emails` or `-r`: Email addresses `;` delimited which will receive the test report when it's finished.
- `--duration` or `-d`: Duration of the test simulation in hours (minimum 0.25 hours) and (default: 0.5 hours)
- `--description` or `-desc`: A description of the test simulation (default: "somnia")

Example:
```bash
$ ./ci/docker/antithesis/run-on-antithesis.sh "user:pass" somnia-12345678-antithesis -r "test@test.com" -d 0.5
```

The script will:
1. Verify the existence of the somnia-config image in the registry
2. Deploy the configuration to Antithesis
3. Antithesis will run the configuration and send a report email to the given email addresses

Note: The deployment will fail if the somnia-config image or any of its referenced images are not found in the registry. Make sure to build and push all images before deploying.

For more info about how this script works, see [Antithesis Webhook](https://antithesis.com/docs/getting_started/webhook/)

## Configuration Details

The `generate-compose.sh` script generates the `docker-compose.yaml` file that is used to *compose* the network either by Antithesis or the `run-config.sh` script.

### Network Setup

- Default number of nodes: 4
- Each node runs in its own container
- Nodes communicate over a Docker bridge network
- Ports are automatically assigned to avoid conflicts

### Services

1. **Somnia Nodes**
   - Each node runs the Somnia binary
   - Has its own data directory and keys
   - Connects to a seed node for network discovery

2. **Gremlin Services** (Optional)
   - Used for transaction testing
   - Requires a transaction log file
   - Distributes test accounts across nodes
   - Each gremlin currently sends transactions to only one node

3. **Sentinel Service**
   - Monitors network health
   - Checks node synchronization and progression
   - Detects stalls and potentially other issues

## Troubleshooting

1. **Build Issues**
   - Ensure you have access to the Docker registry
   - Check that all required files exist
   - Verify Docker and Docker Compose are properly installed

2. **Runtime Issues**
   - Check service logs in the `logs/` directory
   - Verify network connectivity between containers
   - Ensure sufficient system resources are available

3. **Gremlin Issues**
   - Verify the transaction log file exists and is valid
   - Check Gremlin service logs for specific errors
   - Ensure test accounts are properly distributed

4. **Deployment Issues**
   - Verify your Antithesis credentials are correct
   - Ensure all required images are pushed to the registry
   - Check that the image tag matches the one you built
   - Verify the duration is at least 0.25 hours

## Cleanup

The setup automatically cleans up:
- Temporary directories
- Docker containers
- Network resources

To manually clean up:
1. Stop all running containers
2. Remove the `.artifacts/antithesis-run-config` directory
3. Remove any unused Docker images
