# Observability

## Logs

Somnia nodes will output logs to standard out (`stdout`) by default, but can be configured to also log to a file with size-based rotation via the following command-line flags:

```bash
--log-file <path/to/log/file>
--max-log-file-size <bytes>
```

The maximum file size defaults to 256MB, and should generally be sufficient.

When a node is operating correctly, the logs _should_ contain a line like this roughly every ~2 seconds:

```
BootstrapActor latest executed block 5006322 hash 0x0937fed3fb28325b3a640285f06c62730056e21c5daef2052e4ed0df6cfe972d
```

If the block number is not increasing with every log, it indicates that either:

- the chain has stopped progressing, which can be verified in the "Somnia Overview" dashboard
- this node has stopped syncing for some reason, in which case you can check the node's logs for more information

## Metrics

> :warning: Note that at this point in time the metrics exposed are **not** considered _stable_ or an official part of Somnia's API, and may change between versions.

Somnia nodes expose metrics via a local HTTP endpoint, in [Prometheus text-based exposition format](https://prometheus.io/docs/instrumenting/exposition_formats/).
These can be scraped for use in a central monitoring system as well as viewed directly from the node.

- View all metrics:

```bash
curl -s http://localhost:9004/metrics
```

- Search for a particular metric:

```bash
curl http://localhost:9004/metrics | grep <METRIC>
```

Somnia nodes will also push metrics to a central metrics proxy.

The advertised hostname (`local-parameters.advertised-hostname`) will be used as the node ID for metrics by default, but it is recommended to set the `--local-parameters.metrics-node-id` to a custom node ID, e.g.:

```bash
--local-parameters.metrics-node-id <prefix>-<network>-node-<index>
```

This can be disabled by setting the `--local-parameters.push-metrics-interval-ms` to `0`.

### Dashboard (Grafana)

There is a rudimentary Grafana dashboard showcasing some of the node metrics, assuming they have been collected by Prometheus (or something that has a Prometheus-compatible API):

- [Somnia Node (20250701-v0)](https://storage.googleapis.com/somnia-test-assets/grafana/somnia-node-dashboard-20250701-v0.json).

## Alerts

The following metrics and alerts are recommended to ensure that your Somnia node(s) are operating as expected:

- Block height stuck (i.e. not increasing) via the `ledger_block_number` metric
- In the (current) epoch committee via the `in_current_epoch` metric
- Memory RSS usage, depending on environment either via `container_memory_rss` (cAdvisor) or `process_memory_bytes` (process-exporter)

### `SomniaNodeBlockHeightStuck`

Each node should be progressing its block height with _about_ 10 Hz, i.e. 10 blocks per second, and the following alert can be used for ensuring that you're alerted when the node is _not_ progressing with regards to its block height (assuming the use of Prometheus and the metrics that are exposed by each node).

```yaml
- alert: SomniaNodeBlockHeightStuck
  expr: |
    delta(ledger_block_number{job="somnia-node"}[2m]) == 0
  labels:
    severity: critical
  annotations:
    summary: "Somnia node block height stuck."
    description: "Somnia node `{{ $labels.instance }}` has not changed block height in the last 30 seconds."
```

### `SomniaNodeInCurrentEpoch`

Validator nodes _should_ be in the epoch committee when they have caught up with the rest of the validator nodes.
The value of `in_current_epoch` _should_ be `1` when the node is in the current epoch committee, and a `0` value means that it is **not** in the current epoch committee.

```yaml
- alert: SomniaNodeInCurrentEpoch
  expr: |
    in_current_epoch{job="somnia-node"} == 1
  for: 5m
  labels:
    severity: critical
  annotations:
    summary: "Somnia node not in current epoch committee."
    description: "Somnia node `{{ $labels.instance }}` has not been in the epoch committee for the past 5 minutes."
```

### `SomniaNodeHighRSSMemoryUsage`

RSS (Resident Set Size) is the portion of memory occupied by a process that is held in main memory (RAM). This metric:

- Includes the actual memory pages that the process is actively using
- Excludes memory that has been swapped to disk
- Excludes filesystem caches and buffers
- Excludes memory that has been allocated but not yet used
- Excludes shared memory that is shared with other processes

This means that if you see high RSS usage, it indicates that the process is actively using a large amount of physical memory, not just caching or allocating memory.

Following the [recommended specifications](./deploy.md#node-requirements) and default configurations, each node is expected to use 192 GiB RSS (resident) memory.

```yaml
- alert: SomniaNodeHighRSSMemoryUsage
  expr: |
    container_memory_rss{container="node"} > 192 * 1024 * 1024 * 1024
  for: 10m
  labels:
    severity: critical
  annotations:
    summary: "Somnia node high memory usage."
    description: "Somnia node `{{ $labels.instance }}` has had memory usage > 192Gi for the past 10 minutes."
```
