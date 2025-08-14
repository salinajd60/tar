from typing import Dict, List, Optional, TypedDict

from eth_typing import ChecksumAddress, HexStr
from web3.types import StructLog


class ThinkpolAccessListEntry(TypedDict):
    address: ChecksumAddress
    storageKeys: List[HexStr]


# Had to use alternative syntax as 'from' is reserved.
ThinkpolTransaction = TypedDict(
    "ThinkpolTransaction",
    {
        "from": ChecksumAddress,
        "to": Optional[ChecksumAddress],
        "gas": HexStr,
        "gasPrice": Optional[HexStr],
        "maxFeePerGas": Optional[HexStr],
        "maxPriorityFeePerGas": Optional[HexStr],
        "data": HexStr,
        "nonce": HexStr,
        "value": HexStr,
        "accessList": Optional[List[ThinkpolAccessListEntry]],
        "blobVersionedHashes": Optional[List[HexStr]],
    },
)


class ThinkpolBlock(TypedDict):
    number: HexStr
    miner: ChecksumAddress
    timestamp: HexStr
    gasLimit: HexStr
    baseFeePerGas: HexStr
    excessBlobGas: Optional[HexStr]
    mixHash: HexStr
    hash: Optional[HexStr]


class ThinkpolAccountState(TypedDict):
    balance: HexStr
    code: Optional[HexStr]
    nonce: Optional[HexStr]
    storage: Dict[HexStr, HexStr]


# This TypedDict mirrors that in somnia/test/thinkpol/json_test_file.h
class ThinkpolTest(TypedDict):
    name: str
    gasUsed: HexStr
    transaction: ThinkpolTransaction
    block: ThinkpolBlock
    previousBlockHashes: Optional[List[HexStr]]
    preState: Dict[ChecksumAddress, ThinkpolAccountState]
    postState: Dict[ChecksumAddress, ThinkpolAccountState]
    trace: List[StructLog]
    executionMode: str


# Correct trace types (those from web3 are incorrect)


class GethTraceData(TypedDict):
    """Correct version of web3.types.TraceData."""

    balance: HexStr
    nonce: int
    code: str
    storage: Dict[str, str]


class GethDiffModeTrace(TypedDict):
    """Correct version of web3.types.DiffModeTrace."""

    post: Dict[ChecksumAddress, GethTraceData]
    pre: Dict[ChecksumAddress, GethTraceData]


# Correct version of web3.types.PrestateTrace
GethPrestateTrace = Dict[ChecksumAddress, GethTraceData]
