#!/usr/bin/env -S bash -c '$(dirname "$0")/../../run.sh "$0" "$@"'
# Adapts a subset of Ethereum's tests to be used by Somnia.
#
# Usage: python3 ./somnia/tools/ethereum_tests/adapt_ethereum_tests.py [test]
#
# Prerequisites:
# - Git
# - Go
# - Make
#
# Input:
# - Looks for paths ./ethereum/geth and ./ethereum/tests, which are assumed to
#   contain two repos from https://github.com/ethereum/: go-ethereum and tests.
# - If not found, clones those repos to a temporary directory.
# - If "test" is supplied, does everything as usual except only processes one
#   test file.
#
# Output:
# - Creates a tarball in the same dir as the script.
# - Tarball contains a hierarchy of JSON files, each adapted from the matching
#   Ethereum test file in https://github.com/ethereum/tests. These conform to the
#   Thinkpol JSON format.
#
import json
import os
import shutil
import subprocess
import sys
import tarfile
import copy
import pathlib
import tempfile
from shutil import which

from common.util import get_build_version

GETH_COMMIT = "a9ab53d751b018ee493b909d520eb5f3daba6734"
TESTS_COMMIT = "d9fe0fe8ac498d3b1f0eacb25b9afe608439a8b5"


def main():
    # We need Go & Make for compiling Geth.
    if which("go") is None:
        fatal_error("Go is not installed")
    if which("make") is None:
        fatal_error("Make is not installed")

    # Set paths.
    temp_dir = tempfile.mktemp()
    eth_dir = f"{temp_dir}/ethereum_codebases"
    geth_dir = os.path.join(eth_dir, "go-ethereum")
    evm_path = os.path.join(geth_dir, "build/bin/evm")
    orig_tests_dir = os.path.join(eth_dir, "tests")
    adapted_tests_without_trace_dir = "adapted_tests_no_trace"
    adapted_tests_with_trace_dir = "adapted_tests_with_trace"

    # Download and build Geth.
    if not os.path.isdir(geth_dir):
        # Clone geth.
        try:
            print_section_head(f"Cloning Geth to {eth_dir}")
            subprocess.run(
                [
                    "git",
                    "clone",
                    "https://github.com/ethereum/go-ethereum.git",
                    geth_dir,
                ],
                check=True,
            )
            subprocess.run(["git", "checkout", GETH_COMMIT], cwd=geth_dir, check=True)
        except subprocess.CalledProcessError:
            fatal_error("Couldn't clone Geth")

        # Apply our local patch to the geth codebase.
        try:
            print_section_head(f"Patching Geth")
            subprocess.run(
                [
                    "git",
                    "apply",
                    os.path.join(
                        os.path.dirname(os.path.abspath(__file__)),
                        "geth_statetest_patch.diff",
                    ),
                ],
                cwd=geth_dir,
                check=True,
            )
        except subprocess.CalledProcessError:
            fatal_error("Couldn't patch EVM")

        # Compile geth.
        try:
            print_section_head(f"Compiling Geth EVM")
            subprocess.run(["make", "all"], cwd=geth_dir, check=True)
        except subprocess.CalledProcessError:
            fatal_error("Couldn't build EVM")

    # Download Ethereum tests.
    if not os.path.isdir(orig_tests_dir):
        try:
            print_section_head(f"Cloning Ethereum tests to {eth_dir}")
            subprocess.run(
                [
                    "git",
                    "clone",
                    "https://github.com/ethereum/tests.git",
                    orig_tests_dir,
                ],
                check=True,
            )
            subprocess.run(
                ["git", "checkout", TESTS_COMMIT], cwd=orig_tests_dir, check=True
            )
        except subprocess.CalledProcessError:
            fatal_error("Couldn't clone tests")

    # Get tests revision.
    eth_tests_revision = None
    try:
        results = subprocess.run(
            ["git", "rev-parse", "HEAD"],
            cwd=orig_tests_dir,
            check=True,
            capture_output=True,
            text=True,
        )
        eth_tests_revision = results.stdout.strip()
    except subprocess.CalledProcessError:
        fatal_error("Couldn't get Ethereum tests revision")

    # Run and adapt Ethereum's state tests.
    #
    # These are tests parameterised with pre-state, post-state and a transaction. Implementations of Ethereum
    # run the tests by executing the transaction and then checking that the post-state matches.
    #
    # The complication is that the post-state is too Ethereum-specific for us to use in Somnia. Happily
    # though, we can use execute tests in Geth's "evm statetest" with the "--dump" option, to get post-state
    # in the same format as the pre-state. We also use the "--trace" flag to get op-by-op traces suitable for
    # Thinkpol.
    #
    # We package up each test along with its post-state to make a test usable by Somnia.
    print_section_head(f"Running and adapting state tests")
    state_tests_subdir = "GeneralStateTests"
    state_tests_dir = os.path.join(orig_tests_dir, state_tests_subdir)
    num_tests_adapted = 0
    num_files_adapted = 0
    for subdir, _, files in os.walk(state_tests_dir):
        for file in files:
            if not file.endswith(".json"):
                continue

            test_file_path = os.path.join(subdir, file)
            num_files_adapted += 1

            # Load the actual test JSON file.
            with open(test_file_path, "r") as input_file:
                test_objects = json.load(input_file)

            # Iterate through the tests and the subtests, processing each one independently.
            for test_name in test_objects:
                test_object = test_objects[test_name]
                test_index = list(test_objects).index(test_name)

                # Iterate through each fork in the test.
                for fork_name in test_object["post"]:
                    # For now only use Cancun.
                    if fork_name.lower() != "cancun":
                        continue

                    # Iterate through the subtests.
                    for subtest_index in range(len(test_object["post"][fork_name])):

                        # Choose an output file name.
                        output_file_name = os.path.join(
                            subdir,
                            f"{pathlib.Path(file).stem}_test_{test_index}_{fork_name}_subtest_{subtest_index}.json",
                        )
                        no_trace_file_path = os.path.join(
                            adapted_tests_without_trace_dir,
                            os.path.relpath(output_file_name, orig_tests_dir),
                        )
                        trace_file_path = os.path.join(
                            adapted_tests_with_trace_dir,
                            os.path.relpath(output_file_name, orig_tests_dir),
                        )
                        if os.path.exists(no_trace_file_path) and os.path.exists(
                            trace_file_path
                        ):
                            print(f"Skipping {output_file_name} as it exists")
                            continue
                        else:
                            print(f"Building {output_file_name}")

                        # Generate the test file without the trace.
                        generate_test_file(
                            evm_path,
                            test_file_path,
                            copy.deepcopy(test_object),
                            test_name,
                            fork_name,
                            subtest_index,
                            False,
                            no_trace_file_path,
                        )

                        # Generate the test file with the trace.
                        generate_test_file(
                            evm_path,
                            test_file_path,
                            copy.deepcopy(test_object),
                            test_name,
                            fork_name,
                            subtest_index,
                            True,
                            trace_file_path,
                        )

                        num_tests_adapted += 1

    # All done
    print_section_head(
        f"Adapted {num_tests_adapted} tests from {num_files_adapted} files"
    )

    build_version = get_build_version()

    # Tarball the tests with no trace.
    print_section_head(
        f"Creating archive of no trace tests in {adapted_tests_without_trace_dir}"
    )
    tarball_path = f"tests_no_trace_commit_{build_version}.tar.gz"
    with tarfile.open(tarball_path, "w:gz") as tar:
        tar.add(adapted_tests_without_trace_dir, arcname=".")

    # Tarball the tests with traces.
    print_section_head(
        f"Creating archive of trace tests in {adapted_tests_with_trace_dir}"
    )
    tarball_path = f"tests_with_trace_commit_{build_version}.tar.gz"
    with tarfile.open(tarball_path, "w:gz") as tar:
        tar.add(adapted_tests_with_trace_dir, arcname=".")

    # Clean up
    print_section_head(f"Deleting temporary directory {temp_dir}")
    shutil.rmtree(temp_dir)


# Two kinds of fatal error:
# 1) We can't continue
# 2) An assumption failed, so there's no point in continuing without updating the script
def fatal_error(str):
    sys.stderr.write(f"{str}\n")
    exit(1)


# Print a section header in yellow for visibility.
def print_section_head(str):
    sys.stdout.write(f"\033[33m{str}\033[0m\n")


# This will return a regex string which only matches the input string.
def string_to_regex(input_string: str) -> str:
    # Characters that need to be escaped in regex
    special_chars = ".+*?^$()[]{}|\\/"

    # Build the regex pattern by escaping special characters
    pattern = ""
    for char in input_string:
        if char in special_chars:
            pattern += "\\" + char
        elif char == "\n":
            pattern += "\\n"
        elif char == "\t":
            pattern += "\\t"
        elif char == "\r":
            pattern += "\\r"
        elif not (32 <= ord(char) <= 126):  # If not printable ASCII
            pattern += f"\\x{ord(char):02x}"
        else:
            pattern += char

    return "^" + pattern + "$"


# This generates a Thinkpol compatible test file for the given subtest in an Ethereum test JSON.
def generate_test_file(
    evm_path,
    test_file_path,
    test_object,
    test_name,
    fork_name,
    subtest_index,
    include_trace,
    output_file_path,
):
    # Never run a trace for these tests as they are enormous.
    if "vmPerformance" in test_file_path:
        include_trace = False

    # Use the EVM binary to generate the post state for this subtest.
    test_dump = None
    try:
        result = subprocess.run(
            [
                evm_path,
                "statetest",
                "--run",
                string_to_regex(test_name),
                "--statetest.fork",
                fork_name,
                "--statetest.index",
                str(subtest_index),
                "--dump",
                test_file_path,
            ],
            check=True,
            capture_output=True,
            text=True,
        )

        # This is a list of post state, one for each test.
        test_dump = json.loads(result.stdout)

        # There must only be one result.
        assert len(test_dump) == 1
        test_dump = test_dump[0]

    except subprocess.CalledProcessError as e:
        fatal_error(
            f"EVM failed to execute test fixture in {test_file_path}: {e} {e.stderr}"
        )

    # Use the EVM binary to generate the op trace.
    test_trace = None
    if include_trace:
        try:
            result = subprocess.run(
                [
                    evm_path,
                    "statetest",
                    "--run",
                    string_to_regex(test_name),
                    "--statetest.fork",
                    fork_name,
                    "--statetest.index",
                    str(subtest_index),
                    "--trace",
                    "--trace.format",
                    "json",
                    test_file_path,
                ],
                check=True,
                capture_output=True,
                text=True,
            )

            # Geth outputs a list of trace JSONs, one per line, to STDERR.
            test_trace_output = result.stderr

            # The op trace contains a line for each op, ending with a JSON object containing `stateRoot`.
            test_ops = []
            test_outputs = []
            has_seen_state_root = False
            for trace_object in test_trace_output.splitlines():
                trace_object = json.loads(trace_object)

                if "stateRoot" in trace_object:
                    # This is the end of the test. Assert we only see this once (as we should only have one test)
                    assert not has_seen_state_root
                    has_seen_state_root = True
                elif "output" in trace_object:
                    # This is the end of a call frame.
                    assert not has_seen_state_root
                    test_outputs.append(trace_object)
                else:
                    # This is an op.
                    assert not has_seen_state_root
                    test_ops.append(trace_object)
            assert has_seen_state_root

            # Set the trace.
            test_trace = {
                "ops": test_ops,
            }

        except subprocess.CalledProcessError as e:
            fatal_error(f"EVM failed to execute test fixture in {test_file_path}: {e}")

    # Make sure the test passed.
    assert test_dump["pass"]

    # Get the indices into the transaction data for this subtest.
    subtest_indices = test_object["post"][fork_name][subtest_index]["indexes"]

    # Build the transaction from the subtest value of each field.
    transaction = copy.deepcopy(test_object["transaction"])
    assert isinstance(transaction["data"], list)
    assert isinstance(transaction["gasLimit"], list)
    assert isinstance(transaction["value"], list)
    transaction["data"] = transaction["data"][subtest_indices["data"]]
    transaction["gasLimit"] = transaction["gasLimit"][subtest_indices["gas"]]
    transaction["value"] = transaction["value"][subtest_indices["value"]]
    transaction["from"] = transaction["sender"]
    del transaction["sender"]
    transaction["to"] = transaction["to"] if len(transaction["to"]) > 0 else None
    transaction["gas"] = transaction["gasLimit"]
    del transaction["gasLimit"]
    if "accessLists" in transaction:
        assert isinstance(transaction["accessLists"], list)
        access_list = transaction["accessLists"][subtest_indices["data"]]
        transaction["accessList"] = access_list if access_list != None else []
        del transaction["accessLists"]

    # Adapt the pre state to fit the Thinkpol format.
    pre_state = {}
    for address in test_object["pre"]:
        account = test_object["pre"][address]
        # Remove empty code.
        if account["code"].lower() == "0x":
            del account["code"]
        pre_state[address.lower()] = account

    # Adapt the post state to fit the Thinkpol format.
    post_state = {}
    for address in test_dump["state"]["accounts"]:
        account = test_dump["state"]["accounts"][address]
        account["nonce"] = hex(account["nonce"])
        # The balance is given in decimal.
        account["balance"] = hex(int(account["balance"]))
        # Ensure the storage values start with 0x.
        if "storage" in account:
            for key in account["storage"]:
                if not account["storage"][key].startswith("0x"):
                    account["storage"][key] = "0x" + account["storage"][key]
        post_state[address.lower()] = account

    # If an account is present in the pre-state but not in the post-state, it is expected
    # to have been deleted, as Geth dumps all present accounts into the post-state.
    # Mark this as the case.
    for address in pre_state:
        if not address in post_state:
            post_state[address] = {"balance": "0x00", "nonce": "0x00", "storage": {}}

    # Adapt the op trace to fit the Thinkpol format.
    op_trace = None
    if test_trace != None:
        op_trace = []
        for op in test_trace["ops"]:
            if "not defined" in op["opName"]:
                op["op"] = ""
            else:
                op["op"] = op["opName"]
            op["gas"] = int(op["gas"], 16)
            op["gasCost"] = int(op["gasCost"], 16)

            # Rename old operations.
            if op["op"] == "DIFFICULTY":
                op["op"] = "PREVRANDAO"

            if "error" in op:
                # Geth duplicates ops when it reports an execution error in the processing of the op itself.
                # We detect these duplicates and skip them.
                if (
                    len(op_trace) > 0
                    and op_trace[-1]["pc"] == op["pc"]
                    and op_trace[-1]["gas"] == op["gas"]
                ):
                    # Add the error to the previous op.
                    op_trace[-1]["error"] = op["error"]

                    # And don't add this new op.
                    continue

            op_trace.append(op)

    # Build the block from the test environment.
    block = {
        "number": test_object["env"]["currentNumber"],
        "miner": test_object["env"]["currentCoinbase"],
        "timestamp": test_object["env"]["currentTimestamp"],
        "gasLimit": test_object["env"]["currentGasLimit"],
        "baseFeePerGas": test_object["env"]["currentBaseFee"],
        "mixHash": test_object["env"]["currentRandom"],
        "excessBlobGas": test_object["env"]["currentExcessBlobGas"],
    }

    # If the dump includes an execution result, take the used gas from that. Otherwise the transaction has
    # errored so we consume the full gas.
    gas_used = None
    if "executionResult" in test_dump:
        gas_used = hex(test_dump["executionResult"]["UsedGas"])
    else:
        gas_used = transaction["gas"]

    # Build the output JSON for the test. This conforms to the Thinkpol input.
    test_output = {
        "name": test_dump["name"],
        "executionMode": "standard",
        "info": test_object["_info"],
        "transaction": transaction,
        "gasUsed": gas_used,
        "block": block,
        "fork": test_dump["fork"],
        "preState": pre_state,
        "postState": post_state,
    }
    if op_trace != None:
        test_output["trace"] = op_trace

    # Save this file.
    os.makedirs(os.path.dirname(output_file_path), exist_ok=True)
    with open(output_file_path, "w") as output_file:
        json.dump(test_output, output_file, indent=4)
        sys.stdout.write(f"Created Thinkpol test file: {output_file_path}\n")


#################

main()
