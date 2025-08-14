#!/usr/bin/env -S bash -c '$(dirname "$0")/../run.sh "$0" "$@"'
import argparse
import logging


logging.basicConfig(level=logging.DEBUG)
logger = logging.getLogger(__name__)
logger.setLevel(logging.DEBUG)


from common.web3_somnia import SomniaWeb3
from common.debug_divergence import (
    find_earliest_diverging_block,
    get_differing_keys,
)


class Args:
    rpc_urls: list[str] = []


parser = argparse.ArgumentParser(
    description="Find the earliest diverging block given a list of RPC nodes."
)
parser.add_argument(
    "--rpc-url",
    action="append",
    help="The RPC urls, this can be specified multiple times. You must provide at least two.",
    metavar="RPC_URL",
    dest="rpc_urls",
)
args = parser.parse_args(namespace=Args)

# Remove duplicate URLs
args.rpc_urls = list(set(args.rpc_urls))

if len(args.rpc_urls) < 2:
    parser.error("Need to provide at least two distinct RPC URLs via --rpc-url")


w3s = [SomniaWeb3(SomniaWeb3.HTTPProvider(rpc_url)) for rpc_url in args.rpc_urls]

# Start from lowest latest block number of all the nodes.
starting_block = min(w3.eth.get_block_number() for w3 in w3s)

block_number, blocks = find_earliest_diverging_block(w3s, starting_block)
block_hashes = [block["hash"] for block in blocks]  # type: ignore
logger.info(f"First different block: {block_number}")
logger.info(f"Block hashes: {block_hashes}")


# Check for differences in all keys
differing_keys = get_differing_keys(map(dict, blocks))
logger.info("=====================================")
logger.info(f"All differing keys: {differing_keys}")
logger.info("=====================================")
