#!/usr/bin/env -S bash -c '$(dirname "$0")/../../run.sh "$0" "$@"'
"""This script creates a Thinkpol test file from a real Ethereum transaction, and uses Chainlink to get the transaction information from the JSON RPC."""

import json
import os
import sys
import copy
from pathlib import Path
import logging
import argparse
import requests

from common.util import run_command
from common.chainstack import get_chainstack_rpc_url
from common.thinkpol import THINKPOL_TEST_MODES

logger = logging.getLogger(__name__)
logging.basicConfig(level=logging.INFO)


def call_rpc(rpc_url, rpc_name, params):
    # First ensure we have this RPC locally cached.
    escaped_params = json.dumps(params)
    escaped_params = "".join(
        c if c.isalnum() or c in ".-_ " else "_"
        for c in escaped_params.replace(" ", "_")
    )
    cache_path = f"/tmp/thinkpol_cache/{rpc_name}/{escaped_params}.json"
    if not os.path.exists(cache_path):
        # Call the RPC.
        logger.info(f"Calling RPC {rpc_name}: {params}")
        response = requests.post(
            rpc_url,
            json={"jsonrpc": "2.0", "method": rpc_name, "params": params, "id": 1},
            headers={"Content-Type": "application/json"},
        )
        response = response.json()
        assert "result" in response
        assert "error" not in response
        result = response["result"]

        # Create the output directory.
        os.makedirs(os.path.dirname(cache_path), exist_ok=True)

        # And save the result.
        with open(cache_path, "w") as file:
            file.write(json.dumps(result, indent=4))

    # Then return the cached path.
    return json.loads(Path(cache_path).read_text())


def run_with_transaction(transaction_hash, thinkpol_test_mode, rpc_url):
    logger.info(f"Generating Thinkpol test file for {transaction_hash}")

    # Load the transaction.
    transaction = call_rpc(rpc_url, "eth_getTransactionByHash", [transaction_hash])

    # Load the receipt.
    receipt = call_rpc(rpc_url, "eth_getTransactionReceipt", [transaction_hash])

    # Load the block.
    block = call_rpc(rpc_url, "eth_getBlockByHash", [transaction["blockHash"], False])

    # Load the previous 256 blocks in order to support BLOCKHASH. These calls will be cached when running
    # transactions from similar blocks.
    transaction_block_number = int(block["number"], 16)
    historic_block_hashes = []
    for block_number in range(
        transaction_block_number - 1, transaction_block_number - 256, -1
    ):
        historic_block = call_rpc(rpc_url, "eth_getBlockByNumber", [hex(block_number), False])
        historic_block_hashes.append(historic_block["hash"])

    # Load the pre state.
    pre_state = call_rpc(
        rpc_url, 
        "debug_traceTransaction",
        [
            transaction_hash,
            {"tracer": "prestateTracer", "tracerConfig": {"diffMode": False}},
        ],
    )

    # Load the state diff.
    state_diff = call_rpc(
        rpc_url,
        "debug_traceTransaction",
        [
            transaction_hash,
            {"tracer": "prestateTracer", "tracerConfig": {"diffMode": True}},
        ],
    )

    # Load the op trace.
    op_trace = []
    if thinkpol_test_mode.requires_op_trace:
        op_trace_response = call_rpc(
            rpc_url,
            "debug_traceTransaction",
            [
                transaction_hash,
                {
                    "disableStorage": True,
                    # You need both of these depending on which client Chainstack is using.
                    "enableMemory": False,
                    "disableMemory": True,
                },
            ],
        )
        
        op_trace = op_trace_response["structLogs"]

    # Adjust the transaction for Thinkpol.
    transaction["data"] = transaction["input"]
    del transaction["input"]

    # Adjust the state diff for Thinkpol by comparing pre and post.
    addresses_in_state = {}
    for address in state_diff["pre"]:
        addresses_in_state[address] = True
    for address in state_diff["post"]:
        addresses_in_state[address] = True
    post_state = {}
    for address in addresses_in_state:
        # Resolve the post state by applying changes to the pre-state.
        post_account_state = {}

        if address not in state_diff["pre"] and address in state_diff["post"]:
            # This account was created. Use the post state.
            post_account_state = state_diff["post"][address]

        elif address in state_diff["pre"] and address in state_diff["post"]:
            # The account is in pre and post state. Apply the post changes to the pre-state.
            post_account_state = copy.deepcopy(pre_state[address])

            if "balance" in state_diff["post"][address]:
                post_account_state["balance"] = state_diff["post"][address]["balance"]

            if "code" in state_diff["post"][address]:
                post_account_state["code"] = state_diff["post"][address]["code"]

            if "nonce" in state_diff["post"][address]:
                post_account_state["nonce"] = state_diff["post"][address]["nonce"]

            # Load the storage from the diff's pre and post state.
            pre_diff_storage = {}
            if "storage" in state_diff["pre"][address]:
                pre_diff_storage = copy.deepcopy(state_diff["pre"][address]["storage"])
            post_diff_storage = {}
            if "storage" in state_diff["post"][address]:
                post_diff_storage = copy.deepcopy(
                    state_diff["post"][address]["storage"]
                )

            # And load all keys in the diff.
            all_keys_in_diff = {}
            for key in pre_diff_storage:
                all_keys_in_diff[key] = True
            for key in post_diff_storage:
                all_keys_in_diff[key] = True

            # Then resolve the storage in the post, as the lack of a value means it has been deleted.
            for key in all_keys_in_diff:
                if key in pre_diff_storage and key not in post_diff_storage:
                    # The key has been deleted.
                    post_diff_storage[key] = "0x"
                else:
                    # Leave the post value.
                    assert key in post_diff_storage

            # Then apply the post diff to the pre-state.
            if "storage" not in post_account_state:
                post_account_state["storage"] = {}
            for key in post_diff_storage:
                post_account_state["storage"][key] = post_diff_storage[key]

        post_state[address] = post_account_state

    # Then modify the account states for Thinkpol's format.
    for address in pre_state:
        if "nonce" in pre_state[address]:
            pre_state[address]["nonce"] = hex(pre_state[address]["nonce"])
        else:
            pre_state[address]["nonce"] = "0x0"
        if "balance" not in pre_state[address]:
            pre_state[address]["balance"] = "0x0"
    for address in post_state:
        if "nonce" in post_state[address]:
            post_state[address]["nonce"] = hex(post_state[address]["nonce"])
        else:
            post_state[address]["nonce"] = "0x0"
        if "balance" not in post_state[address]:
            post_state[address]["balance"] = "0x0"

    # Build the output file, which conforms to the Thinkpol file format.
    output_object = {
        "name": transaction_hash,
        "executionMode": "standard",
        "gasUsed": receipt["gasUsed"],
        "transaction": transaction,
        "block": block,
        "previousBlockHashes": historic_block_hashes,
        "preState": pre_state,
        "postState": post_state,
        "trace": op_trace,
    }

    # And save this a temporary output.
    output_file = f"/tmp/thinkpol_cache/outputs/{transaction_hash}.json"
    os.makedirs(os.path.dirname(output_file), exist_ok=True)
    logger.info(f"Saving Thinkpol test file for {transaction_hash} to {output_file}")
    with open(output_file, "w") as file:
        file.write(json.dumps(output_object, indent=4))

    # Then run thinkpol on the output.
    run_command(
        f"bazel run --config={thinkpol_test_mode.bazel_config} //somnia/test/thinkpol:run_thinkpol_file -- --test_file {output_file} --thinkpol_test_mode {thinkpol_test_mode.test_mode}"
    )


def run_from_block(starting_block_number, thinkpol_test_mode, rpc_url):
    block_number = starting_block_number
    while True:
        # Load the block.
        block = call_rpc(rpc_url, "eth_getBlockByNumber", [hex(block_number), False])
        logger.info(
            f'Loaded block {block_number} with {len(block["transactions"])} transactions'
        )

        # Iterate through the transactions.
        for transaction_hash in block["transactions"]:
            run_with_transaction(transaction_hash, thinkpol_test_mode, rpc_url)

def main():
    parser = argparse.ArgumentParser(
    description="Runs a thinkpol test on either a single transaction or all transaction contained in a block."
    )

    parser.add_argument('--thinkpol-test-mode', default=0, type=int, help='Specifies the type of thinkpol test that will be run. ' \
    '0: Test Somnia\'s EVM output against Ethereum\'s. ' \
    '1: tests Somnia\'s Prism compiler output to Somnia\'s interpreter output.')

    parser.add_argument('--rpc-url-override', default="", help="The RPC URL which would be used to queryblock information and transaction traces. " \
    "If not specificed the test will request these from ChainStack.")

    subparsers = parser.add_subparsers(dest='command')

    parser_block = subparsers.add_parser('blocks', help='Runs thinkpol on all transactions starting from this block.')
    parser_block.add_argument('--block-number', required=True, type=int, help="The block number to run thinkpol from.")

    parser_transaction = subparsers.add_parser('transaction', help='Runs thinkpol on a single transaction.')
    parser_transaction.add_argument('--transaction-hash', required=True, help="The hash of the executed transaction.")


    args = parser.parse_args()

    # Pull out the Thinkpol test mode.
    thinkpol_test_mode = THINKPOL_TEST_MODES[args.thinkpol_test_mode]

    # Default RPC URL to ChainStack:
    rpc_url = args.rpc_url_override
    if not rpc_url:
        rpc_url = get_chainstack_rpc_url()

    if args.command == "blocks":
        run_from_block(args.block_number, thinkpol_test_mode, rpc_url)
    elif args.command == "transaction":
        run_with_transaction(args.transaction_hash, thinkpol_test_mode, rpc_url)
    else:
        logger.error(f"Thinkpol received invalid subcommand {args.command}.")

if __name__ == "__main__":
    main()
