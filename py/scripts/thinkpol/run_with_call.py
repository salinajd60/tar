#!/usr/bin/env -S bash -c '$(dirname "$0")/../../run.sh "$0" "$@"'
"""This script creates a Thinkpol test file from an eth_call request, and uses chainlink to get the traces."""

import argparse
from datetime import datetime
import json
from pathlib import Path
from typing import List, Optional, cast
import hashlib
import logging

from eth_typing import BlockIdentifier, HexStr
from web3 import Web3
from web3.types import (
    TxParams,
    RPCEndpoint,
    OpcodeTrace,
    StateOverride,
)

from common.thinkpol import thinkpol_test_from_traces, Thinkpol, THINKPOL_TEST_MODES
from common.thinkpol_types import GethDiffModeTrace, GethPrestateTrace, ThinkpolTest
from common.chainstack import get_chainstack_rpc_url
from common.web3_rpc_cache import RpcCacheMiddleware, make_rpc_cache_middleware

logger = logging.getLogger(__name__)


def generate_call_thinkpol_test_name(
    call_request: TxParams,
    block_identifier: Optional[BlockIdentifier],
    state_override: Optional[StateOverride],
) -> str:
    """Generate a unique name for a given call test."""
    unique_part = hashlib.sha256(
        json.dumps([call_request, block_identifier, state_override]).encode("utf-8")
    ).hexdigest()[:16]
    time_part = datetime.now().strftime("%Y%m%d-%H%M%S")
    return f"call-{unique_part}-{time_part}"


def generate_thinkpol_call_test(
    w3: Web3,
    test_name: str,
    call_request: TxParams,
    block_identifier: Optional[BlockIdentifier],
    state_override: Optional[StateOverride],
) -> ThinkpolTest:
    """Generate a Thinkpol test from eth_call request parameters."""

    # Default to latests
    if block_identifier is None:
        block_identifier = cast(BlockIdentifier, "latest")

    # Grab the latest block
    block_data = w3.eth.get_block(block_identifier)

    # Grab the hashes for the past 256 blocks
    previous_blocks: List[HexStr] = []
    assert "number" in block_data
    for block_number in range(block_data["number"] - 1, block_data["number"] - 256, -1):
        previous_block = w3.eth.get_block(block_number)
        assert "hash" in previous_block
        previous_blocks.append(Web3.to_hex(previous_block["hash"]))

        w3.geth.debug.trace_transaction

    # Load the pre state.
    pre_state: GethPrestateTrace = w3.manager.request_blocking(
        RPCEndpoint("debug_traceCall"),
        [
            call_request,
            "latest",
            {"tracer": "prestateTracer", "tracerConfig": {"diffMode": False}},
        ],
    )

    # Load the state diff.
    state_diff: GethDiffModeTrace = w3.manager.request_blocking(
        RPCEndpoint("debug_traceCall"),
        [
            call_request,
            "latest",
            {"tracer": "prestateTracer", "tracerConfig": {"diffMode": True}},
        ],
    )

    # Load the op trace.
    op_trace: OpcodeTrace = w3.manager.request_blocking(
        RPCEndpoint("debug_traceCall"),
        [
            call_request,
            "latest",
            {
                "disableStorage": True,
                # You need both of these depending on which client Chainstack is using.
                "enableMemory": False,
                "disableMemory": True,
            },
        ],
    )

    thinkpol_test = thinkpol_test_from_traces(
        test_name,
        call_request,
        block_data,
        previous_blocks,
        pre_state,
        state_diff,
        op_trace,
    )

    return thinkpol_test


def run_with_call(
    w3: Web3,
    call_request: TxParams,
    block_identifier: Optional[BlockIdentifier],
    state_override: Optional[StateOverride],
    thinkpol_test_mode,
):
    test_name = generate_call_thinkpol_test_name(
        call_request, block_identifier, state_override
    )
    test_path = Thinkpol.get_test_path(test_name)

    logger.info(f"Generating Thinkpol test file from an eth_call request.")
    thinkpol_test = generate_thinkpol_call_test(
        w3, test_name, call_request, block_identifier, state_override
    )

    logger.info(f"Saving generated test to {test_path}.")
    test_path.parent.mkdir(parents=True, exist_ok=True)
    with test_path.open("w") as file:
        json.dump(thinkpol_test, file)

    # Run thinkpol with the call test.
    Thinkpol.run(test_path, thinkpol_test_mode)


def main():
    # Setup logger
    logging.basicConfig(level=logging.INFO)

    class Args:
        eth_call_parameters: str
        thinkpol_test_mode_id: int = 0

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "eth_call_parameters",
        help="The parameters passed to an eth_call request as a JSON-encoded string.",
    )
    parser.add_argument(
        "--thinkpol-test-mode", help="The thinkpol test mode, currently accepts 0 or 1."
    )
    args = parser.parse_args(namespace=Args)

    # Validate / pull out thinkpol test mode
    thinkpol_test_mode = THINKPOL_TEST_MODES[args.thinkpol_test_mode_id]

    # Validate / split out the eth_call params.
    parameters = json.loads(args.eth_call_parameters)
    tx_params: TxParams = {}
    block_identifier: Optional[BlockIdentifier] = None
    state_override: Optional[StateOverride] = None
    if isinstance(parameters, list):
        if len(parameters) < 1 or len(parameters) > 3:
            parser.error("Invalid parameters.")

        tx_params = parameters[0]

        if len(parameters) >= 2:
            block_identifier = parameters[1]
        if len(parameters) >= 3:
            state_override = parameters[2]
    elif isinstance(parameters, dict):
        tx_params = parameters[0]
    else:
        parser.error("Invalid parameters.")

    # Setup Web3 client
    w3 = Web3(Web3.HTTPProvider(get_chainstack_rpc_url()))
    w3.middleware_onion.add(
        make_rpc_cache_middleware(
            Path("/tmp/thinkpol_cache/rpc"),
            [
                RPCEndpoint("debug_traceTransaction"),
                RPCEndpoint("debug_traceBlock"),
                RPCEndpoint("debug_traceCall"),
            ],
        ),
        "rpc_cache_middleware",
    )

    # Run
    run_with_call(w3, tx_params, block_identifier, state_override, thinkpol_test_mode)


if __name__ == "__main__":
    main()
