# Run local test deployment

You can run a local deployment using the script `./ci/run-local-deployment.sh`. This will run 4 nodes
locally, as well as 4 load testers which will send random ERC-20 transactions onto the chain.

```
NETWORK_PRESET=mainnet-small ./ci/run-local-deployment.sh
```

The RPC API will be available for each node on ports `6500`, `6501`, `6502` and `6503`.

This local chain is set up with a special `DEVELOPMENT_ADMIN` private key used to add stake for the 4 test nodes
to be able to join the committee. This is not added in the real mainnet, but is used for the local test. 

This local chain is also setup with a series of test private keys, each funded with 2^200 tokens. These
private keys can be found in `somnia/genesis/genesis_state.cc` and can be used to fund other scripts.
