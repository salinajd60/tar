from typing import Any, Iterable, Optional, Sequence
import logging

from hexbytes import HexBytes
from web3 import Web3
from web3.types import BlockData, TxReceipt

logger = logging.getLogger(__name__)


def all_equal(items: Iterable) -> bool:
    return len(set(items)) <= 1


def get_differing_keys(dicts: Iterable[dict[str, Any]]) -> list[str]:
    differing_keys = []
    keys: set[str] = set()
    for dict_ in dicts:
        keys = keys.union(set(dict_.keys()))
    for key in keys:
        values = [dict_[key] for dict_ in dicts]
        if not all_equal(values):
            differing_keys.append(key)
    return differing_keys


def find_earliest_diverging_block(
    w3s: Sequence[Web3], initial_block_number: int
) -> tuple[int, list[BlockData]]:
    """
    Given a list of web3 clients pointing to several nodes which have diverged,
    start from a given block number and find the first diverging block.

    Returns a tuple of (block_number, list of blocks) for the diverging block.
    """
    block_number = initial_block_number
    while True:
        logger.info(f"Querying block {block_number}")
        blocks = [w3.eth.get_block(block_number) for w3 in w3s]

        block_hashes = [block["hash"] for block in blocks]  # type: ignore
        if all_equal(block_hashes):
            # Blocks are the same, look deeper
            block_number += 1
            continue

        # We are in a differing block, check whether this is the first by checking the parent hash
        parent_hashes = [block["parentHash"] for block in blocks]  # type: ignore
        if not all_equal(parent_hashes):
            # The parent blocks differ, so lets go there (to find the first differing block)
            block_number -= 1
            continue

        # We are in the differing block (i.e. block_number is the first differing block)
        return (block_number, blocks)


def find_first_diverging_receipt(
    w3s: Sequence[Web3], transaction_hashes: Sequence[HexBytes]
) -> Optional[tuple[int, list[TxReceipt]]]:
    """
    Given a list of web3 clients and a list of transaction hashes, check if all the nodes agree on the receipts.

    Returns None if they agree, otherwise returns a tuple (index in transaction_hashes, transaction receipt) of the first differing receipt.
    """
    for i, transaction_hash in enumerate(transaction_hashes):
        receipts = [w3.eth.get_transaction_receipt(transaction_hash) for w3 in w3s]
        if not all_equal(receipts):
            return i, receipts
    return None
