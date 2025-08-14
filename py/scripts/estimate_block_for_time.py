#!/usr/bin/env -S bash -c '$(dirname "$0")/../run.sh "$0" "$@"'
import argparse
import logging
import math
from datetime import datetime, UTC
from zoneinfo import ZoneInfo

from common.web3_somnia import SomniaWeb3


logger = logging.getLogger(__name__)

BLOCK_RATE = 10

print(f"BLOCK_RATE = {BLOCK_RATE}")


class Args:
    rpc_url: str
    timestamp: str


parser = argparse.ArgumentParser(
    description="Find the earliest diverging block given a list of RPC nodes."
)
parser.add_argument(
    "timestamp",
    help='The UTC timestamp to estimate the block number for in "YYYY-MM-DD HH:MM:SS" format (e.g. 1:30pm on 3rd July 2025 is "2025-07-03 13:30:00")',
)
parser.add_argument(
    "--rpc-url", default="https://dream-rpc.somnia.network", help="The RPC url."
)
args = parser.parse_args(namespace=Args)

goal_timestamp = datetime.fromisoformat(args.timestamp)
if goal_timestamp.tzinfo == None:
    print("Provided timestamp didn't specify timezone, assuming UTC.")
    goal_timestamp = goal_timestamp.replace(tzinfo=UTC)

# Convert to UTC
goal_timestamp = goal_timestamp.astimezone(tz=UTC)

print("Predicting block number for:")
print(f"          UTC: {goal_timestamp:%c (%Z)}")
print(
    f"Europe/London: {goal_timestamp.astimezone(tz=ZoneInfo("Europe/London")):%c (%Z)}"
)
print(f"        Local: {goal_timestamp.astimezone():%c (%Z)}")

w3 = SomniaWeb3(SomniaWeb3.HTTPProvider(args.rpc_url))

block = w3.eth.get_block("latest")
latest_number = block["number"]  # type: ignore
latest_timestamp = datetime.fromtimestamp(block["timestamp"], tz=UTC)  # type: ignore

if goal_timestamp <= latest_timestamp:
    print("Provided timestamp in the past (<= timestamp on latest block). Quitting.")
    exit(0)

seconds_after_latest = (goal_timestamp - latest_timestamp).total_seconds()
blocks_after_latest = math.floor(seconds_after_latest * BLOCK_RATE)

goal_block = latest_number + blocks_after_latest
print(f"Predicted block number (at block rate {BLOCK_RATE}): {goal_block}")
