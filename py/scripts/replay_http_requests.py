import re
import json
import time
import argparse
import requests
import websocket
import itertools
from urllib.parse import urlparse
from pathlib import Path
from typing import Dict, Generator
from concurrent.futures import ThreadPoolExecutor, as_completed

LOG_LINE_PATTERN = re.compile(
    r"API HTTP server received request [\w-]+: (?P<method>POST|GET) (?P<payload>(\{.*\}|\[.*\]))"
)


def is_websocket_url(url):
    scheme = urlparse(url).scheme
    return scheme in ("ws", "wss")


def log_to_file(file_path: str, message: str):
    with open(file_path, "a") as f:
        f.write(message + "\n")


def extract_rpc_methods(payload):
    if isinstance(payload, dict):
        return [payload.get("method", "")]
    elif isinstance(payload, list):
        return [item.get("method", "") for item in payload if isinstance(item, dict)]
    return []


def read_logs_from_directory(log_dir: str) -> Generator[Dict, None, None]:
    files = sorted(Path(log_dir).glob("current.log.*"))

    for file_path in files:
        with open(file_path, "r") as f:
            for line in f:
                if "API HTTP server received request" not in line:
                    continue

                match = LOG_LINE_PATTERN.search(line)
                if not match:
                    continue

                http_method = match.group("method")
                raw_payload = match.group("payload")
                
                try:
                    payload_json = json.loads(raw_payload)
                    rpc_methods = extract_rpc_methods(payload_json)
                    yield {
                        "http_method": http_method,
                        "rpc_methods": rpc_methods,
                        "payload": payload_json,
                        "raw_payload": raw_payload,
                    }
                except json.JSONDecodeError:
                    print(f"Failed to parse JSON: {raw_payload}")


def replay_request(index, base_url, payload, timestamp, methods):
    headers = {"Content-Type": "application/json"}
    response = requests.post(base_url, json=payload, headers=headers, timeout=10)
    log_entry = (
        f"[{timestamp}] Replaying #{index} - Sent {methods} (HTTP)\n"
        f"Request: {json.dumps(payload)}\n"
        f"Response: {response.status_code} - {response.text}\n"
        f"{'-'*60}"
    )

    return log_entry


def replay_request_ws(index, base_url, payload, timestamp, methods):
    ws = websocket.create_connection(base_url, timeout=10)
    ws.send(json.dumps(payload))
    response = ws.recv()
    ws.close()
    log_entry = (
        f"[{timestamp}] Replaying #{index} - Sent {methods} (WebSocket)\n"
        f"Request: {payload}\n"
        f"Response: {response}\n"
        f"{'-'*60}"
    )

    return log_entry


def replay(
    index: int, request_data: Dict, base_url: str, log_file_path: str, replay_functor
):
    try:
        timestamp = time.strftime("%Y-%m-%d %H:%M:%S", time.localtime())
        payload = request_data["payload"]
        methods = ", ".join(request_data.get("rpc_methods", ["unknown"]))
        log_entry = replay_functor(index, base_url, payload, timestamp, methods)
        print(log_entry)
        log_to_file(log_file_path, log_entry)

    except Exception as e:
        print(f"[{timestamp}] WebSocket Error on index {index}: {e}")


def main():
    parser = argparse.ArgumentParser(description="Replay HTTP requests from logs.")
    parser.add_argument("log_dir", help="Directory containing log files")
    parser.add_argument(
        "--base-url", default="http://localhost:8545", help="Base URL for requests"
    )
    parser.add_argument(
        "--rpc-method",
        help="Replay all requests for a specific RPC method name (e.g. eth_chainId)",
    )
    parser.add_argument(
        "--index", type=int, default=0, help="Replay a specific message by index"
    )
    parser.add_argument(
        "--delay", type=float, default=1.0, help="Delay between requests in seconds"
    )
    parser.add_argument(
        "--all", action="store_true", help="Replay all messages in order"
    )
    parser.add_argument(
        "--list-methods",
        action="store_true",
        help="List unique RPC method names found in logs",
    )
    parser.add_argument(
        "--skip-methods", help="Comma-separated list of RPC methods to skip"
    )
    parser.add_argument(
        "--log-file", default="replay_output.log", help="Path to output log file"
    )
    parser.add_argument(
        "--threads",
        type=int,
        default=1,
        help="Replay requests in parallel using threads",
    )

    args = parser.parse_args()
    requests = read_logs_from_directory(args.log_dir)

    # Handle skipping of methods
    skip_methods = set()
    if args.skip_methods:
        skip_methods = {m.strip() for m in args.skip_methods.split(",")}
        print(f"Skipping the following methods: {', '.join(skip_methods)}")

    def should_skip(request):
        return any(method in skip_methods for method in request.get("rpc_methods", []))

    # Apply skip filter lazily
    requests = (req for req in requests if not should_skip(req))

    # Apply index slicing lazily
    requests = itertools.islice(requests, args.index, None)

    # Apply rpc_method filter if set
    if args.rpc_method:
        requests = (
            req for req in requests if args.rpc_method in req.get("rpc_methods", [])
        )

    print("Replaying requests.")

    if args.rpc_method or args.all:
        with ThreadPoolExecutor(max_workers=args.threads) as executor:
            replay_functor = replay_request
            if is_websocket_url(args.base_url):
                replay_functor = replay_request_ws
            futures = (
                executor.submit(
                    replay, i, req, args.base_url, args.log_file, replay_functor
                )
                for i, req in enumerate(requests)
            )
            for future in as_completed(futures):
                try:
                    future.result()
                except Exception as e:
                    print(f"[ERROR] Future raised an exception: {e}")
    elif args.list_methods:
        unique_methods = sorted(
            {
                method
                for req in requests
                for method in req.get("rpc_methods", [])
                if method
            }
        )
        print("\n📋 Unique RPC Methods Found:")
        for method in unique_methods:
            print(f" - {method}")
    else:
        print("No action specified. Use --index, --rpc-method, or --all.")


if __name__ == "__main__":
    main()
