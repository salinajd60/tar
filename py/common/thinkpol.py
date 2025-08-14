from dataclasses import dataclass
from pathlib import Path
from typing import Dict, List, cast
import json
import logging

from eth_typing import ChecksumAddress, HexStr
from web3 import Web3
from web3.types import (
    BlockData,
    OpcodeTrace,
    TxParams,
)

from common.thinkpol_types import (
    GethDiffModeTrace,
    GethPrestateTrace,
    GethTraceData,
    ThinkpolTransaction,
    ThinkpolAccessListEntry,
    ThinkpolAccountState,
    ThinkpolTest,
    ThinkpolBlock,
)
from common.util import run_command

logger = logging.getLogger(__name__)


@dataclass
class ThinkpolTestMode:
    bazel_config: str
    test_mode: int
    requires_op_trace: bool


THINKPOL_TEST_MODES = [
    ThinkpolTestMode("thinkpol", 0, True),
    ThinkpolTestMode("thinkpol_prism", 1, False),
]


class Thinkpol:
    @staticmethod
    def get_test_path(test_name: str) -> Path:
        """Returns the path to where the cached test for a particular test name should be stored."""
        return Path("/tmp/thinkpol_cache/outputs") / f"{test_name}.json"

    @staticmethod
    def run(test_file: Path, thinkpol_test_mode: ThinkpolTestMode):
        assert test_file.exists() and test_file.is_file()
        run_command(
            f"bazel run --config={thinkpol_test_mode.bazel_config} //somnia/test/thinkpol:run_thinkpol_file -- --test_file {test_file} --thinkpol_test_mode {thinkpol_test_mode.test_mode}"
        )


def run_thinkpol_test(thinkpol_test: ThinkpolTest):
    # Save the test to a temporary file.
    output_file = Path("/tmp/thinkpol_cache/outputs") / f"{thinkpol_test["name"]}.json"
    output_file.parent.mkdir(parents=True, exist_ok=True)
    logger.info(f"Saving Thinkpol test {repr(thinkpol_test["name"])} to {output_file}")

    with output_file.open() as file:
        json.dump(thinkpol_test, file)

    # Then run thinkpol on the output.


def thinkpol_transaction_from_tx_params(tx_params: TxParams) -> ThinkpolTransaction:
    ZERO_ADDRESS = Web3.to_checksum_address("0x" + ("00" * 20))
    thinkpol_transaction: ThinkpolTransaction = {
        "from": ZERO_ADDRESS,
        "to": None,
        "gas": Web3.to_hex(5_000_000),  # TODO: go back to HexStr("0x0"),
        "gasPrice": None,
        "maxPriorityFeePerGas": None,
        "maxFeePerGas": None,
        "data": HexStr("0x"),
        "nonce": HexStr("0x0"),
        "value": HexStr("0x0"),
        "accessList": None,
        "blobVersionedHashes": None,
    }

    if "gasPrice" in tx_params:
        assert "maxPriorityFeePerGas" not in tx_params
        assert "maxFeePerGas" not in tx_params
        thinkpol_transaction["gasPrice"] = Web3.to_hex(tx_params["gasPrice"])
    elif "maxPriorityFeePerGas" in tx_params or "maxFeePerGas" in tx_params:
        assert "maxPriorityFeePerGas" in tx_params
        assert isinstance(tx_params["maxPriorityFeePerGas"], str)
        assert "maxFeePerGas" in tx_params
        assert isinstance(tx_params["maxFeePerGas"], str)
        thinkpol_transaction["maxPriorityFeePerGas"] = HexStr(
            tx_params["maxPriorityFeePerGas"]
        )
        thinkpol_transaction["maxPriorityFeePerGas"] = HexStr(
            tx_params["maxPriorityFeePerGas"]
        )
    else:
        # Sensible default
        # TODO: make thinkpol do this for us
        thinkpol_transaction["gasPrice"] = HexStr(hex(3_000_000_000))

    if "from" in tx_params:
        thinkpol_transaction["from"] = Web3.to_checksum_address(tx_params["from"])
    if "to" in tx_params:
        thinkpol_transaction["to"] = Web3.to_checksum_address(tx_params["to"])
    if "gas" in tx_params:
        thinkpol_transaction["gas"] = HexStr(hex(tx_params["gas"]))
    if "data" in tx_params:
        data = tx_params["data"]
        if isinstance(data, str):
            # Already hex-encoded
            thinkpol_transaction["data"] = HexStr(data)
        else:  # isinstance(data, bytes)
            thinkpol_transaction["data"] = Web3.to_hex(data)
    if "nonce" in tx_params:
        thinkpol_transaction["nonce"] = HexStr(hex(tx_params["nonce"]))
    if "value" in tx_params:
        thinkpol_transaction["value"] = HexStr(hex(tx_params["value"]))
    if "accessList" in tx_params:
        thinkpol_transaction["accessList"] = []
        for access_list_entry in tx_params["accessList"]:
            thinkpol_transaction["accessList"].append(
                ThinkpolAccessListEntry(
                    address=Web3.to_checksum_address(access_list_entry["address"]),
                    storageKeys=list(access_list_entry["storageKeys"]),
                )
            )
    if "blobVersionedHashes" in tx_params:
        thinkpol_transaction["blobVersionedHashes"] = []
        for hash_ in tx_params["blobVersionedHashes"]:
            if isinstance(hash_, str):
                thinkpol_transaction["blobVersionedHashes"].append(HexStr(hash_))
            else:  # isinstance(hash_, bytes)
                thinkpol_transaction["blobVersionedHashes"].append(Web3.to_hex(hash_))

    return thinkpol_transaction


def thinkpol_block_from_block_data(block_data: BlockData) -> ThinkpolBlock:
    assert "number" in block_data
    assert "miner" in block_data
    assert "timestamp" in block_data
    assert "gasLimit" in block_data
    assert "baseFeePerGas" in block_data
    assert "mixHash" in block_data
    thinkpol_block = ThinkpolBlock(
        number=HexStr(Web3.to_hex(block_data["number"])),
        miner=Web3.to_checksum_address(block_data["miner"]),
        timestamp=HexStr(Web3.to_hex(block_data["timestamp"])),
        gasLimit=HexStr(Web3.to_hex(block_data["gasLimit"])),
        baseFeePerGas=HexStr(Web3.to_hex(block_data["baseFeePerGas"])),
        excessBlobGas=None,
        mixHash=HexStr(Web3.to_hex(block_data["mixHash"])),
        hash=None,
    )
    return thinkpol_block


def thinkpol_account_state_from_trace_data(
    trace_data: GethTraceData,
) -> ThinkpolAccountState:
    return ThinkpolAccountState(
        balance=trace_data.get("balance", HexStr("0x0")),
        code=HexStr(trace_data.get("code", "0x")),
        nonce=HexStr(hex(trace_data.get("nonce", 0))),
        storage=cast(Dict[HexStr, HexStr], trace_data.get("storage", {})),
    )


def thinkpol_account_state_from_trace_data_diff(
    pre: GethTraceData, post: GethTraceData
) -> ThinkpolAccountState:
    # Start with the prestate.
    thinkpol_account_state = thinkpol_account_state_from_trace_data(pre)

    # Update it with the post state (for the simpler keys).
    if "balance" in post:
        thinkpol_account_state["balance"] = post.get("balance", HexStr("0x0"))
    if "code" in post:
        thinkpol_account_state["code"] = HexStr(post.get("code", "0x"))
    if "nonce" in post:
        thinkpol_account_state["nonce"] = HexStr(hex(post.get("nonce", 0)))

    # Now we work out the resulting storage.
    pre_storage = pre.get("storage", {})
    post_storage = post.get("storage", {})
    all_keys_in_diff = pre_storage.keys() | post_storage.keys()
    for key in all_keys_in_diff:
        if key in pre_storage and key not in post_storage:
            # If the key is present in pre but not post, it's been deleted.
            thinkpol_account_state["storage"][HexStr(key)] = HexStr("0x")
        elif key in post_storage:
            # If there is a key present in post, the key was overwritten.
            thinkpol_account_state["storage"][HexStr(key)] = HexStr(post_storage[key])
        else:
            # Otherwise, we keep the key that was in pre.
            assert key in pre_storage

    # Return the resolved account state.
    return thinkpol_account_state


def thinkpol_test_from_traces(
    name: str,
    tx_params: TxParams,
    block_data: BlockData,
    previous_block_hashes: List[HexStr],
    pre_state: GethPrestateTrace,
    state_diff: GethDiffModeTrace,
    op_trace: OpcodeTrace,
) -> ThinkpolTest:
    thinkpol_pre_state: Dict[ChecksumAddress, ThinkpolAccountState] = {}

    # Format Thinkpol's prestate
    for address, trace_data in pre_state.items():
        thinkpol_pre_state[address] = thinkpol_account_state_from_trace_data(trace_data)
    thinkpol_post_state: Dict[ChecksumAddress, ThinkpolAccountState] = {}

    # Calculate and format Thinkpol's poststate
    addresses_in_state = state_diff["pre"].keys() | state_diff["post"].keys()
    for address in addresses_in_state:
        # Resolve the post state by applying changes to the pre-state.
        if address not in state_diff["pre"] and address in state_diff["post"]:
            # This account was created. Use the post state.
            thinkpol_post_state[address] = thinkpol_account_state_from_trace_data(
                state_diff["post"][address]
            )
        elif address in state_diff["pre"] and address in state_diff["post"]:
            thinkpol_post_state[address] = thinkpol_account_state_from_trace_data_diff(
                state_diff["pre"][address], state_diff["post"][address]
            )

    thinkpol_transaction = thinkpol_transaction_from_tx_params(tx_params)
    thinkpol_block = thinkpol_block_from_block_data(block_data)

    # Assertions to make type linter happy
    assert "gas" in op_trace
    assert "structLogs" in op_trace

    # Build the output file, which conforms to the Thinkpol file format.
    return ThinkpolTest(
        name=name,
        gasUsed=HexStr(hex(op_trace["gas"])),
        transaction=thinkpol_transaction,
        block=thinkpol_block,
        previousBlockHashes=previous_block_hashes,
        preState=thinkpol_pre_state,
        postState=thinkpol_post_state,
        trace=op_trace["structLogs"],
        executionMode="simulated",  # TODO: pass this through from caller
    )
