from typing import Any, List, Optional, Tuple
import json
from pathlib import Path

from web3 import AsyncWeb3, Web3
from web3.middleware import Web3Middleware
from web3.middleware.base import Web3MiddlewareBuilder
from web3.types import (
    AsyncMakeRequestFn,
    AsyncMakeBatchRequestFn,
    MakeBatchRequestFn,
    MakeRequestFn,
    RPCEndpoint,
    RPCResponse,
)


def make_rpc_cache_middleware(
    cache_dir: Path, methods_to_cache: List[RPCEndpoint]
) -> type[Web3MiddlewareBuilder]:
    class RpcCacheMiddlewareBuilder(Web3MiddlewareBuilder):
        @staticmethod
        def build(w3: AsyncWeb3 | Web3, *args: Any, **kwargs: Any) -> Web3Middleware:
            middleware = RpcCacheMiddleware(w3)
            middleware.cache_dir = cache_dir
            middleware.methods_to_cache = methods_to_cache
            return middleware

    return RpcCacheMiddlewareBuilder


class RpcCacheMiddleware(Web3Middleware):
    methods_to_cache: List[RPCEndpoint] = [
        RPCEndpoint("debug_traceTransaction"),
        RPCEndpoint("debug_traceBlock"),
        RPCEndpoint("debug_traceCall"),
    ]
    cache_dir: Path = Path("/tmp/rpc_cache")

    def _get_rpc_cache_path(self, method, params) -> Path:
        escaped_params = json.dumps(params)
        escaped_params = "".join(
            c if c.isalnum() or c in ".-_ " else "_"
            for c in escaped_params.replace(" ", "_")
        )
        return self.cache_dir / method / f"{escaped_params}.json"

    def _read_cached_result(self, method: RPCEndpoint, params: Any) -> Optional[Any]:
        # Get the cache path.
        cache_path = self._get_rpc_cache_path(method, params)

        if cache_path.exists():
            # Return the cached result.
            with cache_path.open() as file:
                return json.load(file)
        else:
            # This method/params combination is not present in cache.
            return None

    def _write_cached_result(self, method: RPCEndpoint, params: Any, result: Any):
        # Get the cache path.
        cache_path = self._get_rpc_cache_path(method, params)

        # Create the parent directories.
        cache_path.parent.mkdir(parents=True, exist_ok=True)

        # And save the result.
        with cache_path.open("w") as file:
            file.write(Web3.to_json(result))

    def wrap_make_request(self, make_request: MakeRequestFn) -> MakeRequestFn:
        def wrapped(method: RPCEndpoint, params: Any) -> RPCResponse:
            if method in self.methods_to_cache:
                cached_result = self._read_cached_result(method, params)
                if cached_result is None:
                    response = make_request(method, params)
                    # Only cache result if it is not an error.
                    if "result" in response:
                        self._write_cached_result(method, params, response["result"])
                    return response
                else:
                    return RPCResponse(jsonrpc="2.0", id="0", result=cached_result)
            else:
                return make_request(method, params)

        return wrapped

    def wrap_make_batch_request(
        self,
        make_batch_request: MakeBatchRequestFn,
    ) -> MakeBatchRequestFn:
        def wrapped(
            requests: List[Tuple[RPCEndpoint, Any]],
        ) -> List[RPCResponse] | RPCResponse:
            # TODO: impl for batch requests
            return make_batch_request(requests)

        return wrapped

    async def async_wrap_make_request(
        self,
        make_request: AsyncMakeRequestFn,
    ) -> AsyncMakeRequestFn:
        async def wrapped(method: RPCEndpoint, params: Any) -> RPCResponse:
            # TODO: impl for async requests
            return await make_request(method, params)

        return wrapped

    async def async_wrap_make_batch_request(
        self,
        make_batch_request: AsyncMakeBatchRequestFn,
    ) -> AsyncMakeBatchRequestFn:
        async def wrapped(
            requests: List[Tuple[RPCEndpoint, Any]],
        ) -> List[RPCResponse] | RPCResponse:
            # TODO: impl for async batch requests
            return await make_batch_request(requests)

        return wrapped
