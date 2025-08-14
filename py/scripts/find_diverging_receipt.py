#!/usr/bin/env -S bash -c '$(dirname "$0")/../run.sh "$0" "$@"'
import argparse
import json
import sys
import logging
from typing import Sequence, cast
from hexbytes import HexBytes


logging.basicConfig(level=logging.DEBUG)
logger = logging.getLogger(__name__)
logger.setLevel(logging.DEBUG)


from common.web3_somnia import SomniaWeb3
from common.debug_divergence import (
    all_equal,
    find_first_diverging_receipt,
)


class Args:
    rpc_urls: list[str] = []
    block_number: int


parser = argparse.ArgumentParser(
    description="Given a block number, find any receipt divergences between a list of RPC nodes."
)
parser.add_argument(
    "--rpc-url",
    action="append",
    help="The RPC urls, this can be specified multiple times. You must provide at least two.",
    metavar="RPC_URL",
    dest="rpc_urls",
)
parser.add_argument(
    "--block-number", help="The block number to check for receipt divergences."
)
args = parser.parse_args(namespace=Args)

# Remove duplicate URLs
args.rpc_urls = list(set(args.rpc_urls))
if len(args.rpc_urls) < 2:
    parser.error("Need to provide at least two distinct RPC URLs via --rpc-url")

w3s = [SomniaWeb3(SomniaWeb3.HTTPProvider(rpc_url)) for rpc_url in args.rpc_urls]

logger.info(f"Checking block number {args.block_number} for receipt divergence...")

blocks = [w3.eth.get_block(args.block_number) for w3 in w3s]
receipt_root_hashes = [block["receiptsRoot"] for block in blocks]  # type: ignore

if all_equal(receipt_root_hashes):
    logger.info(
        f"No divergence in receipt root for block {args.block_number}. All agree on receiptsRoot={receipt_root_hashes[0]}"
    )
    sys.exit()

logger.info(f"Divergent receiptsRoot found: {receipt_root_hashes}")

transaction_hashes_from_each_node = [cast(Sequence[HexBytes], block["transactions"]) for block in blocks]  # type: ignore

if not all_equal(transaction_hashes_from_each_node):
    logger.info(
        f"Transaction list differs in block {args.block_number}, this is likely the cause of divergent receipts."
    )
    sys.exit()

transaction_hashes = transaction_hashes_from_each_node[0]

result = find_first_diverging_receipt(w3s, transaction_hashes)

if result is None:
    logger.info("All receipts equal - but receiptsRoot are not.")
    sys.exit()

transaction_index, receipts = result
transaction_hash = transaction_hashes[transaction_index]

logger.info(
    f"Transaction hash {transaction_hash} (block: {args.block_number}, index: {transaction_index}) has diverging receipt."
)

formatted_output = json.dumps([dict(receipt) for receipt in receipts], indent=2)
logger.info(f"Receipts: {formatted_output}")
