#!/usr/bin/env -S bash -c '$(dirname "$0")/../run.sh "$0" "$@"'
import argparse
import json
from common.web3_somnia import SomniaWeb3


class Args:
    rpc_url: str


parser = argparse.ArgumentParser(description="Get the public keys of an RPC node.")
parser.add_argument("--rpc-url", required=True, help="The RPC url.")
args = parser.parse_args(namespace=Args)

# Query somnia_nodePublicKeys.
w3 = SomniaWeb3(SomniaWeb3.HTTPProvider(args.rpc_url))
keys = w3.somnia.get_node_public_keys()

# Pretty print the response as JSON to stdout
print(json.dumps(dict(keys), indent=2))
