#!/usr/bin/env -S bash -c '$(dirname "$0")/../run.sh "$0" "$@"'
import argparse
import logging
import math
from datetime import datetime, UTC, timedelta
from zoneinfo import ZoneInfo

from common.web3_somnia import SomniaWeb3


logger = logging.getLogger(__name__)

BLOCK_RATE = 10

print(f"BLOCK_RATE = {BLOCK_RATE}")


class Args:
    rpc_url: str
    block_number: int


parser = argparse.ArgumentParser(
    description="Find the earliest diverging block given a list of RPC nodes."
)
parser.add_argument(
    "block_number",
    type=int,
    help="The block number you want to predict the time of.",
)
parser.add_argument(
    "--rpc-url", default="https://dream-rpc.somnia.network", help="The RPC url."
)
args = parser.parse_args(namespace=Args)

w3 = SomniaWeb3(SomniaWeb3.HTTPProvider(args.rpc_url))

block = w3.eth.get_block("latest")
latest_number = block["number"]  # type: ignore
latest_timestamp = datetime.fromtimestamp(block["timestamp"], tz=UTC)  # type: ignore

if latest_number >= args.block_number:
    print("Block already exists, getting its timestamp")
    block = w3.eth.get_block(args.block_number)
    timestamp = datetime.fromtimestamp(block["timestamp"], tz=UTC)  # type: ignore
else:
    print("Block after latest, estimating time.")
    blocks_after_latest = args.block_number - latest_number
    seconds_after_latest = blocks_after_latest / BLOCK_RATE
    timestamp = latest_timestamp + timedelta(seconds=seconds_after_latest)

print(f"Predicted timestamp:")
print(f"  UTC: {timestamp:%c (%Z)}")
print(f"Local: {timestamp.astimezone():%c (%Z)}")
