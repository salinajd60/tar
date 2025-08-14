#!/usr/bin/env python3
"""
Blockchain Sentinel - Somnia Node Monitoring Tool
==================================================

This script monitors the progression of the Somnia blockchain nodes by periodically checking
if their latest block numbers are increasing. It can monitor multiple nodes simultaneously
and alert if any node stops progressing for a specified duration.

Usage:
------
./sentinel.py --node-urls http://localhost:6500 http://localhost:6501 \
                  [--check-interval 10] [--stall-threshold 60] [--verbose]

Arguments:
----------
--node-urls          : List of Somnia node RPC URLs to monitor (required)
--check-interval     : How often to check block progression in seconds (default: 10)
--stall-threshold    : How long a node can go without a new block before alerting in seconds (default: 60)
--verbose            : Enable verbose (DEBUG level) logging

Dependencies:
------------
- Python 3.6+
- requests library (install with: pip install requests)
- antithesis library (install with: pip install antithesis)
"""

import argparse
import logging
import requests
import time
from datetime import datetime
from typing import Dict, List, Optional
from antithesis.assertions import unreachable
from antithesis.lifecycle import setup_complete

# Configure logging
logging.basicConfig(
    format='%(asctime)s [%(name)s][%(levelname)s] %(message)s'
)
logger = logging.getLogger("evm-sentinel")

class BlockchainSentinel:
    def __init__(
        self,
        node_urls: List[str],
        check_interval_seconds: int = 10,
        stall_threshold_seconds: int = 60,
        verbose: bool = False,
        startup_grace_period_seconds: int = 600,
    ):
        """
        Initialize the blockchain sentinel.
        
        Args:
            node_urls: List of Ethereum node RPC URLs to monitor
            check_interval_seconds: How often to check block progression (in seconds)
            stall_threshold_seconds: How long a node can go without a new block before alerting (in seconds)
            verbose: Whether to enable verbose logging (DEBUG level)
            startup_grace_period_seconds: How long to wait for nodes to become available during startup (in seconds)
        """
        self.node_urls = node_urls
        self.check_interval_seconds = check_interval_seconds
        self.stall_threshold_seconds = stall_threshold_seconds
        self.startup_grace_period_seconds = startup_grace_period_seconds
        
        # Set logging level based on verbose flag
        if verbose:
            logger.setLevel(logging.DEBUG)
        else:
            logger.setLevel(logging.INFO)
        
        # Track the latest block number and timestamp for each node
        self.node_states: Dict[str, Dict] = {}
        for url in node_urls:
            self.node_states[url] = {
                "latest_block": None,
                "last_update_time": None
            }

    def call_rpc(self, url: str, method: str, params: List) -> Optional[Dict]:
        """
        Make an Ethereum JSON-RPC call to the specified node with retry functionality.
        
        Args:
            url: The RPC endpoint URL
            method: The RPC method name (e.g., "eth_blockNumber")
            params: The parameters for the RPC call
            
        Returns:
            The result of the RPC call or None if all retry attempts failed
        """
        try:
            logger.debug(f"Calling {method} on {url} with params: {params}")
            
            response = requests.post(
                url,
                json={
                    "jsonrpc": "2.0",
                    "method": method,
                    "params": params,
                    "id": 1
                },
                headers={"Content-Type": "application/json"},
                timeout=10  # Add timeout to prevent hanging
            )
            
            if response.status_code != 200:
                logger.error(f"HTTP error {response.status_code} from {url}: {response.text}")
                return None
                
            data = response.json()
            
            if "error" in data:
                logger.error(f"RPC error from {url}: {data['error']}")
                return None
                
            return data.get("result")
            
        except Exception as e:
            logger.error(f"Exception calling {method} on {url}: {str(e)}")
            return None

    def get_latest_block_number(self, url: str) -> Optional[int]:
        """
        Get the latest block number from the specified node.
        
        Args:
            url: The RPC endpoint URL
            
        Returns:
            The latest block number as an integer, or None if the call failed
        """
        result = self.call_rpc(url, "eth_blockNumber", [])
        
        if result is not None:
            return int(result, 16)
        
        return None

    def wait_for_nodes_startup(self) -> bool:
        """
        Wait for nodes to become available during startup.
        
        Returns:
            True if all nodes eventually became available with block number > 0, False otherwise
        """
        logger.info(f"Waiting up to {self.startup_grace_period_seconds} seconds for nodes to become available with block number > 0...")
        
        start_time = datetime.now()
        
        while True:
            
            # Check if we've exceeded the grace period
            elapsed_time = (datetime.now() - start_time).total_seconds()
            if elapsed_time > self.startup_grace_period_seconds:
                logger.warning(f"Startup grace period of {self.startup_grace_period_seconds} seconds exceeded")
                break
                
            # Check if any nodes are available with block number > 0
            available_nodes = 0
            for url in self.node_urls:
                block_number = self.get_latest_block_number(url)
                if block_number is not None and block_number > 0:
                    available_nodes += 1
                    logger.info(f"Node {url} is available with block number {block_number}")
                    
                    # Initialize node state
                    self.node_states[url]["latest_block"] = block_number
                    self.node_states[url]["last_update_time"] = datetime.now()
                elif block_number is not None:
                    logger.debug(f"Node {url} is responding but has block number {block_number} (waiting for > 0)")
                else:
                    logger.debug(f"Node {url} is not responding")
            
            # If all nodes are available, we're good to go
            if available_nodes == len(self.node_urls):
                logger.info(f"All {len(self.node_urls)} nodes are available with block number > 0 after {elapsed_time:.1f} seconds")
                return True
                
            # If some nodes are available but not all, log progress
            if available_nodes > 0:
                logger.info(f"{available_nodes}/{len(self.node_urls)} nodes available with block number > 0 after {elapsed_time:.1f} seconds")
            else:
                logger.info(f"No nodes available with block number > 0 yet after {elapsed_time:.1f} seconds")
                
            # Wait before trying again
            time.sleep(min(10, self.check_interval_seconds))
            
        # If we get here, we've either exceeded the grace period or max retries
        available_nodes = sum(1 for url in self.node_urls 
                            if self.get_latest_block_number(url) is not None and self.get_latest_block_number(url) > 0)
        if available_nodes == 0:
            logger.error("No nodes became available with block number > 0 during startup grace period")
            return False
            
        logger.warning(f"Only {available_nodes}/{len(self.node_urls)} nodes available with block number > 0 after startup grace period")
        return available_nodes > 0

    def check_progression(self) -> bool:
        """
        Check all nodes for block progression.
        
        Returns:
            True if the blockchain is progressing (i.e. new blocks are being created), False otherwise
        """
        current_time = datetime.now()
        blockchain_progressing = False
        
        for url in self.node_urls:
            block_number = self.get_latest_block_number(url)
            node_state = self.node_states[url]
            
            if block_number is None:
                block_number = node_state["latest_block"]
                # RPC call failed - check time since last successful update
                logger.warning(f"Node {url} is temporarily unreachable. "
                               f"Last successful block number: {block_number}")

                
            if block_number > node_state["latest_block"]:
                # Block has progressed on this node
                logger.info(f"Node {url} progressed from block {node_state['latest_block']} to {block_number}")
                node_state["latest_block"] = block_number
                node_state["last_update_time"] = current_time
                blockchain_progressing = True
            else:
                # Block has not progressed on this node
                time_since_update = current_time - node_state["last_update_time"]
                logger.info(
                    f"Node {url} still at block {node_state['latest_block']} "
                    f"for {time_since_update.total_seconds():.1f} seconds"
                )

        max_block_number = max(state["latest_block"] for state in self.node_states.values())
        
        # Check if the blockchain as a whole has stalled
        if not blockchain_progressing:
            # Calculate time since last update for any node
            max_last_update = max(state["last_update_time"] for state in self.node_states.values())
            time_since_last_progress = (current_time - max_last_update).total_seconds()
            stall_message = (
                f"Blockchain has not progressed after {time_since_last_progress:.1f} seconds. "
                f"Maximum block number: {max_block_number}"
            )
            
            # Only report a stall if it exceeds the threshold
            if time_since_last_progress > self.stall_threshold_seconds:
                logger.error(stall_message)
                unreachable("Blockchain stalled", {"block_number": max_block_number})
                return False

            logger.warning(stall_message)

        else:
            logger.info(f"Blockchain is progressing. Maximum block number: {max_block_number}")
        
        return True

    def run(self) -> None:
        """
        Run the sentinel monitoring loop.
        """
        logger.info(f"Starting blockchain sentinel monitoring {len(self.node_urls)} nodes")
        logger.info(f"Check interval: {self.check_interval_seconds} seconds")
        logger.info(f"Stall threshold: {self.stall_threshold_seconds} seconds")
        logger.info(f"Startup grace period: {self.startup_grace_period_seconds} seconds")
        logger.info(f"Log level: {logging.getLevelName(logger.level)}")
        
        # Wait for nodes to become available during startup
        if not self.wait_for_nodes_startup():
            unreachable("Not all nodes became available during startup grace period", {"grace_period": self.startup_grace_period_seconds})
            return
        
        # Emit a setup complete lifecycle event
        setup_complete({"msg": "All nodes are ready"})
        time.sleep(self.check_interval_seconds)

        try:
            while True:
                try:
                    is_progressing = self.check_progression()
                    
                    if not is_progressing:
                        logger.warning("Blockchain is not progressing!")
                    
                    time.sleep(self.check_interval_seconds)
                except Exception as e:
                    # Log but continue for other exceptions
                    logger.exception(f"Error during node check: {str(e)}")
                    
        except KeyboardInterrupt:
            logger.info("Sentinel monitoring stopped by user")
        except Exception as e:
            logger.exception(f"Unexpected error in sentinel: {str(e)}")
            raise

def main():
    parser = argparse.ArgumentParser(description="Monitor Ethereum blockchain progression")
    parser.add_argument(
        "--node-urls", 
        nargs="+", 
        required=True,
        help="List of Ethereum node RPC URLs to monitor"
    )
    parser.add_argument(
        "--check-interval", 
        type=int, 
        default=10,
        help="How often to check block progression (in seconds)"
    )
    parser.add_argument(
        "--stall-threshold", 
        type=int, 
        default=60,
        help="How long a node can go without a new block before alerting (in seconds)"
    )
    parser.add_argument(
        "--verbose", 
        action="store_true",
        help="Enable verbose (DEBUG level) logging"
    )
    parser.add_argument(
        "--startup-grace-period", 
        type=int, 
        default=300,
        help="How long to wait for nodes to become available during startup (in seconds)"
    )
    
    args = parser.parse_args()
    
    sentinel = BlockchainSentinel(
        node_urls=args.node_urls,
        check_interval_seconds=args.check_interval,
        stall_threshold_seconds=args.stall_threshold,
        verbose=args.verbose,
        startup_grace_period_seconds=args.startup_grace_period,
    )
    
    try:
        sentinel.run()
    except KeyboardInterrupt:
        logger.info("Sentinel monitoring stopped by user")
    except Exception as e:
        logger.exception(f"Error in sentinel: {str(e)}")
        raise

if __name__ == "__main__":
    main()
