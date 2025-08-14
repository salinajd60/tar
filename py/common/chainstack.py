"""Utility to get a chainstack RPC URL for interacting with an Ethereum instance."""

from pathlib import Path

from common.util import get_command_output

_CHAINSTACK_CACHE_FILE = Path("/tmp/chainstack_rpc_url.txt")

_chainstack_url: str | None = None


def get_chainstack_rpc_url() -> str:
    """Gets the chainstack URL from gcloud. Requires that the user is logged in using `gcloud auth login`. This is then cached in memory."""
    global _chainstack_url
    if _chainstack_url is None:
        if _CHAINSTACK_CACHE_FILE.exists():
            _chainstack_url = _CHAINSTACK_CACHE_FILE.read_text()
        else:
            _chainstack_url = get_command_output(
                f'gcloud secrets versions access latest --secret="chainstack-url" --project=somnia-global-infra'
            )
            _CHAINSTACK_CACHE_FILE.write_text(_chainstack_url)
    return _chainstack_url
