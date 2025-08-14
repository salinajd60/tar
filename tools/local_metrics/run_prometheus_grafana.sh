#!/bin/bash

set -e -x
cd "$(dirname "$0")"

# Kill all containers when we exit this script.
PROMETHEUS_CONTAINER="somnia-prometheus"
GRAFANA_CONTAINER="somnia-grafana"
function killContainers {
    docker stop $PROMETHEUS_CONTAINER || true
    docker stop $GRAFANA_CONTAINER || true
}
trap killContainers SIGINT SIGTERM

# Run prometheus as a detached container.
docker run -d \
    --name "$PROMETHEUS_CONTAINER" \
    --network host \
    -p 9090:9090 \
    -v ./prometheus.yml:/etc/prometheus/prometheus.yml \
    --rm \
    prom/prometheus:v2.31.2

# Run grafana as a detached container.
mkdir -p ./grafana-data
docker run -d \
    --name "$GRAFANA_CONTAINER" \
    --network host \
    -p 3000:3000 \
    --user $(id -u):$(id -g) \
    --volume ./grafana-data:/var/lib/grafana \
    --rm \
    grafana/grafana-oss

# And then run until we get an interrupt.
echo "Prometheus running on http://localhost:9090/"
echo "Grafana running on http://localhost:3000/. Username and password: admin"
sleep infinity
