from typing import Any, Dict, Optional, Sequence, Type, TypedDict, Union
from ens import ENS
from web3 import BaseProvider, Web3
from web3.module import Module
from web3.method import Method
from web3.types import RPCEndpoint
from eth_typing import ChecksumAddress, HexStr
from web3._utils.empty import Empty, empty  # type: ignore
from typing import Callable


class SomniaRPC:
    somnia_isReady = RPCEndpoint("somnia_isReady")
    somnia_nodePublicKeys = RPCEndpoint("somnia_nodePublicKeys")


class EpochNodePublicKeys(TypedDict):
    address: ChecksumAddress
    ecdsa_public_key: HexStr  # should be 33 bytes
    bls_public_key: HexStr  # should be 96 bytes
    bls_proof_of_possesion: HexStr  # should be 192 bytes
    bls_proof_of_address: HexStr  # should be 65 bytes


class SomniaModule(Module):
    is_ready: Method[Callable[[], bool]] = Method(SomniaRPC.somnia_isReady)
    get_node_public_keys: Method[Callable[[], EpochNodePublicKeys]] = Method(
        SomniaRPC.somnia_nodePublicKeys
    )


class SomniaWeb3(Web3):
    """A patched web3.Web3 to make IDEs autocomplete for .somnia"""

    somnia: SomniaModule

    def __init__(
        self,
        provider: Optional[BaseProvider] = None,
        middleware: Optional[Sequence[Any]] = None,
        modules: Optional[Dict[str, Union[Type[Module], Sequence[Any]]]] = None,
        external_modules: Optional[
            Dict[str, Union[Type[Module], Sequence[Any]]]
        ] = None,
        ens: Union[ENS, "Empty"] = empty,
    ) -> None:
        if external_modules is None:
            external_modules = {}
        external_modules["somnia"] = SomniaModule
        super(SomniaWeb3, self).__init__(
            provider, middleware, modules, external_modules, ens
        )
