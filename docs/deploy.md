# Running a Somnia node

Somnia is a single CLI binary, and has multiple subcommands:

* `somnia node`: This starts a Somnia node.
* `somnia create-genesis-block`: This can be used to create a genesis block. The genesis block is saved into the same 
  "storage database" which `node` uses. This is only required to start your own chain.
* `somnia generate-private-keys`: This can be used to generate random ECDSA and BLS keys required to run a
  validator node.

## Node requirements

Our exact node requirements have not been finalised yet, but the provisional specifications are:

* CPU
  - 16 cores / 32 threads, or more
  - AMD Gen 3 or newer
  - Intel Ice Lake or newer
  - 2.8GHz base clock speed, or faster
  - x86-64 with AVX2 support required (meaning we do not support Rosetta)
* RAM
  - 192GB or more
  - Error Correction Code (ECC) memory is suggested
* Disk
  - PCIe Gen3 x4 NVME SSD, or better
  - 4TB or larger. High TBW suggested
* Internet connection
  - 1 Gbit/s
* GPUs
  - Not necessary at this time

## Setup

In order to download the build, please run:

```bash
gcloud auth login
gcloud storage cp gs://somnia-releases/binaries/<release-tag> somnia
chmod +x ./somnia
```

and then add `somnia` to your `PATH`. The binary has no dependencies besides Linux.

`<release-tag>` should been provided to by the team, and follows this pattern: `somnia-${GIT_SHA}-${BUILD_CONFIG}`, e.g. `somnia-abcdef012345678-release`.

You may need to ask the team for appropriate Google Cloud Platform permissions for `gcloud` to be able
to access the release bucket (which is not yet public).

### Verifying the binary

All release binaries released after 2025-07-22 include a SHA256 hash and are cryptographically signed with GPG.

The signatures are signed with the following public key:

```
Somnia CI Builder <somnia-ci-builder@metaversal.foundation>
RSA key: 21D5D29D4AEF7B686D867F03A78826397E5BBCEE
```

You can get the public key from a keyserver:

```bash
gpg --keyserver keys.openpgp.org --recv-keys 21D5D29D4AEF7B686D867F03A78826397E5BBCEE
```

To verify the binary integrity and authenticity:

```bash
# Download the SHA256 hash file
gcloud storage cp gs://somnia-releases/binaries/<release-tag>.sha256 somnia.sha256

# Verify the SHA256 hash
sha256sum -c somnia.sha256

# Download the signature file
gcloud storage cp gs://somnia-releases/binaries/<release-tag>.sig somnia.sig

# Verify the signature (you'll need the public key)
gpg --verify somnia.sig somnia
```

Verify that the binary is working correctly with `somnia --help`.

## Running a full node

A full node will join the network, and execute all new blocks, but will not contribute to consensus. You
can therefore run a full node without any staked token, or any private keys.

To run a full node on testnet, serving the JSON RPC API on port `8545`:

```bash
somnia \
    node \
    --parameters-preset testnet \
    --local-parameters.api-http-port 8545 \
    --local-parameters.storage-database-directory storage \
    --local-parameters.metrics-node-id <prefix>-<network>-node-<index>
```

This will connect to the testnet seed peer (whose address is hardcoded in the build,
but can be changed with `--local-parameters.seed-peer.peer-address` and 
`--local-parameters.seed-peer.hostname peer-0.infra.testnet.somnia.network`), and use
that node to discover the rest of the network, and join the running blockchain.

The "storage database" is a RocksDB database which stores all persistent information needed for the node to
run, except the live world state (whose snapshots are still stored in the storage database). In this example,
the storage database is persisted in the `storage` directory.

The node has synchronised successfully when you can see `latest executed block` increasing in the logs.

You can then use the node's RPC JSON API (compatible with Ethereum's JSON RPC API), for example:

```
curl --data '{"jsonrpc":"2.0","method":"eth_blockNumber","id":1}' http://localhost:8545
```

## Running an archive node

By default Somnia nodes:

* Prune historical data, to target `--local-parameters.storage-database-local-parameters.target-database-size-bytes` bytes.
* Sync to the latest epoch (i.e. "snap sync"). This means nodes will skip historical data for the epochs it was offline for.

You can run an archive node by appending `--parameters-preset archive` to the CLI flags. This will automatically:

* Set `--local-parameters.storage-database-local-parameters.target-database-size-bytes` to `0` to disable pruning.
* Set `--local-parameters.bootstrap-parameters.no-history-gaps true` in order to force the node to start syncing from the first epoch it
  does not locally have the history data for. This means even on a node restart, you will keep all historical data.

To run an archive node, serving the JSON RPC API on port `8545`:

```bash
somnia \
    node \
    --parameters-preset testnet \
    --parameters-preset archive \
    --local-parameters.api-http-port 8545 \
    --local-parameters.storage-database-directory storage \
    --local-parameters.metrics-node-id <prefix>-<network>-node-<index>
```

## Running an RPC node

By default Somnia nodes will serve all standard RPCs except:
* `debug` tracing RPCs
* RPCs that read world state on historical blocks (e.g. eth_call, eth_getBalance not on latest block tag).

These RPC require an additional preset to enable (as they require more indexed data).

You can enable these additional RPCs by appending `--parameters-preset rpc` to the CLI flags. You will need to
replay your node from a fresh storage database after enabling this preset, in order to generate the
correct indices.

It is also recommended to run RPC nodes as archive nodes, to be able to serve the full history. If you
wish to do this, also include `--parameters-preset archive` in the CLI flags.

To run an RPC node, serving the JSON RPC API on port `8545`:

```bash
somnia \
    node \
    --parameters-preset testnet \
    --parameters-preset archive \
    --parameters-preset rpc \
    --local-parameters.api-http-port 8545 \
    --local-parameters.storage-database-directory storage \
    --local-parameters.metrics-node-id <prefix>-<network>-node-<index>
```

### API proxy

Somnia includes a feature we refer to as the "API proxy". An RPC node can be optionally configured to detect when it is
missing the required history for an RPC, and in this case proxy the RPC to a different archival node. This can be used
to avoid requiring all archival data for RPC nodes, while still allowing those RPC nodes to serve the majority of RPCs 
(as only a minority will request old data).

To enable this, add the following parameter to the RPC node, where `archive_node_hostname` points to a websocket RPC URL
that is able to serve archival RPCs:

```
--local-parameters.api-parameters.proxy-websocket-url "ws://<archive_node_hostname>"
```

Note that in this case you will want to remove the `--parameters-preset archive` flag for the RPC nodes, as they no longer
require archival data. In this case the RPC node will prune its own storage database like a standard validator.

## Running a validator node

In order to run Somnia as a validator which contributes to consensus, you need to supply the node with the private keys of
an account which has been added to the validator set. Please contact VSF for details on getting added to the validator set.

Somnia requires a ECDSA key and a BLS signature key. You can use `somnia generate-private-keys` to generate random keys, for example:

```bash
somnia generate-private-keys --output-file keys.json
```

This key file can be passed to `somnia node` using `--key-file keys.json`. Passing this flag will setup the node with
that identity, and the node will contribute to consensus automatically if that identity is added to the validator set.

Validators are required to be externally accessible from a hostname or IP address. This is so that all validators can
directly connect to each other. You must pass the advertised hostname for your node via `--local-parameters.advertised-hostname`,
which **must be externally accessible on the "protocol" and "data" ports, which default to 9000 and 9001**.

To run a validator node, serving the JSON RPC API on port `8545`:

```bash
somnia \
    node \
    --parameters-preset testnet \
    --local-parameters.api-http-port 8545 \
    --local-parameters.storage-database-directory storage \
    --local-parameters.metrics-node-id <prefix>-<network>-node-<index> \
    --local-parameters.advertised-hostname <externally-accessible-hostname-or-ip> \
    --key-file keys.json
```

### Managing validator committee membership

Validators may need to temporarily leave or rejoin the committee.
This can be done by sending a transaction to the staking contract.
There are helper commands to do this:

To leave the committee, you can run:

```bash
somnia \
    leave-validator-set \
    --rpc-websocket-url <rpc-websocket-url> \
    --validator-key-file keys.json
```

To rejoin the committee, you can run:

```bash
somnia \
    join-validator-set \
    --rpc-websocket-url <rpc-websocket-url> \
    --validator-key-file keys.json
```

Note that in order to join the committee, the validator account must have been given the `STAKER_ROLE` role, and have sufficiently staked balances.

## Metrics

Somnia nodes will push metrics to a central metrics proxy.

The advertised hostname (`local-parameters.advertised-hostname`) will be used as the node ID for metrics by default, but it is recommended to set the `--local-parameters.metrics-node-id` to a custom node ID, which should be **unique** per node, e.g.:

```
--local-parameters.metrics-node-id <prefix>-<network>-node-<index>
```

This can be disabled by setting the `--local-parameters.push-metrics-interval-ms` to `0`.

For more information about observability [go here](./observability.md).
