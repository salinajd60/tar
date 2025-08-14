# Geth Node

This folder contains everything you need to run a geth node in GCP for using its RPC.

## Preparing images

The helm chart is already configured with an image, but if you need to build them again for whatever reason, simply run `./build-and-push-geth.sh`.

## Running geth

There are two scripts to manage the deployment:
- `./geth_up.sh` to start the node.
- `./geth_down.sh` to stop the ndoe

The data is persisted in a PVC, so data if you `geth_down.sh` followed by `geth_up.sh`, the node will still have its state.

## Accessing the RPC

Once geth is running, you can run `./geth_portforward.sh` to forward a local port to the API. The RPC api will be available at `https://127.0.0.1:8545`.

You can test the API with:

```
curl http://localhost:8545/ \
  -X POST \
  -H "Content-Type: application/json" \
  -d '{"method":"eth_blockNumber", "id":0, "jsonrpc":"2.0"}' 
```