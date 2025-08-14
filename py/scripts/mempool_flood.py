#!/usr/bin/env python3

import argparse
import inspect
import logging
import time
import os
from web3 import Web3, HTTPProvider
from eth_account import Account
from eth_account.signers.local import LocalAccount
from blspy import PrivateKey as BLSPrivateKey
from eth_utils import to_checksum_address
from concurrent.futures import ThreadPoolExecutor
from threading import Thread
import os
import logging
import inspect

Account.enable_unaudited_hdwallet_features()


def setup_logging(log_file):
    logging.basicConfig(
        filename=log_file,
        level=logging.INFO,
        format="%(asctime)s %(levelname)s %(message)s",
    )


def log(msg, **kwargs):
    frame = inspect.currentframe().f_back
    locals_ = frame.f_locals.copy()

    # Merge in any additional formatting variables (e.g., error=err)
    locals_.update(kwargs)

    try:
        fmsg = msg.format(**locals_)
    except Exception as format_err:
        fmsg = f"[LOG FORMAT ERROR] {msg} (formatting failed: {format_err})"

    logging.info(fmsg)
    print(fmsg)


def generate_ecdsa_account() -> LocalAccount:
    return Account.create()


def generate_bls_keypair():
    sk = BLSPrivateKey.from_bytes(os.urandom(32))
    pk = sk.get_g1()
    return sk, pk


def fund_accounts(w3, genesis_account, new_accounts, amount_eth, gas_price_wei, dry_run):
    nonce = 0 if dry_run else w3.eth.get_transaction_count(genesis_account.address)
    log(f"[*] Funding {len(new_accounts)} accounts from {genesis_account.address}")
    log(f"[*] nonce={nonce} gas_price={gas_price_wei} amount={amount_eth} ETH")

    for acct in new_accounts:
        tx = {
            'to': acct.address,
            'value': Web3.to_wei(amount_eth, 'ether'),
            'gas': 21000,
            'gasPrice': gas_price_wei,
            'nonce': nonce,
        }
        signed_tx = genesis_account.sign_transaction(tx)
        if dry_run:
            log(f"[DRY RUN] Would send funding tx to {acct.address[:10]}... nonce={nonce}")
        else:
            tx_hash = w3.eth.send_raw_transaction(signed_tx.raw_transaction)
            log(f" → Funding tx to {acct.address[:10]}...: {tx_hash.hex()}")
            receipt = w3.eth.wait_for_transaction_receipt(tx_hash, timeout=120)
            if receipt.status == 1:
                log(f" → Funding tx to {acct.address[:10]}... confirmed: {tx_hash.hex()}")
            else:
                log(f"[!] Funding tx to {acct.address[:10]}... failed: {tx_hash.hex()}")
        log(f"[*] nonce={nonce}")    
        time.sleep(1)  # Avoid nonce collision
        if not dry_run:
            nonce = w3.eth.get_transaction_count(genesis_account.address)
        else:
            nonce += 1


def send_transactions_for_account(transaction_type, w3, acct, to_address, txs_per_account, gas_price_wei, value_eth, dry_run, wait_for_receipt=False, ddos_pending=False):
    try:
        nonce = 0 if dry_run else w3.eth.get_transaction_count(acct.address, 'pending')
        if ddos_pending:
            txs_per_account += 1
            nonce += 2  # Force transactions to stay pending.  We start at two, because once the mempool is full, we
            # will want to submit a transaction with a smaller nonce because that should be accepted even with a full mempool.
        log(f"[{transaction_type}] Sending transactions from {acct.address[:10]}... nonce={nonce}")
        for i in range(txs_per_account + 1):
            tx = {
                'to': to_address,
                'value': Web3.to_wei(value_eth, 'ether'),
                'gas': 21000,
                'gasPrice': gas_price_wei,
                'nonce': nonce if not ddos_pending or i < txs_per_account else i
            }
            signed_tx = acct.sign_transaction(tx)
            if dry_run:
                log(f"[DRY RUN] [{transaction_type}] {acct.address[:10]}... would send tx {i + 1}/{txs_per_account}")
            else:
                try:
                    tx_hash = w3.eth.send_raw_transaction(signed_tx.raw_transaction)
                    log(f"[{transaction_type}] {acct.address[:10]}... sent tx {i + 1}/{txs_per_account}: {tx_hash.hex()}")
                    nonce += 1
                    if wait_for_receipt:
                        start = time.time()
                        receipt = w3.eth.wait_for_transaction_receipt(tx_hash, timeout=180)
                        end = time.time()
                        duration = end - start
                        log(f"[{transaction_type}] tx_hash: {tx_hash.hex()} Receipt status: {receipt.status}, block: {receipt.blockNumber}, gas used: {receipt.gasUsed}, time to confirm: {duration:.2f} sec")
                except Exception as err:
                    log(f"[{transaction_type}] [Error] Error sending transactions from {acct.address[:10]}... {err}", err=err)
                    continue
    except Exception as err:
        log(f"[{transaction_type}] [Error] Error preparing transactions for {acct.address[:10]}... {err}", err=err)


def stress_send_transactions(w3, valid_accounts, ddos_pending_accounts, insufficient_funds_accounts, to_address, txs_per_account, gas_price_wei, value_eth, threads, dry_run):
    log(f"[*] Starting stress transactions with concurrent thread pools")

    def run_valid_transactions():
        if valid_accounts:
            log("[*] Starting valid transactions...")
            os.nice(os.nice(0) + 5)
            with ThreadPoolExecutor(max_workers=threads/3) as valid_executor:
                valid_executor.map(
                    lambda acct: send_transactions_for_account(
                        "Valid", w3, acct, to_address, txs_per_account, gas_price_wei, value_eth, dry_run,
                        True, False
                    ),
                    (acct for acct in valid_accounts)
                )

    def run_ddos_pending_transactions():
        if ddos_pending_accounts:
            log("[*] Starting DDoS pending transactions...")
            with ThreadPoolExecutor(max_workers=(threads/3) * 2) as ddos_executor:
                ddos_executor.map(
                    lambda acct: send_transactions_for_account(
                        "Pending", w3, acct, to_address, txs_per_account, gas_price_wei, value_eth, dry_run,
                        False, True
                    ),
                    (acct for acct in ddos_pending_accounts)
                )

    def run_insufficient_funds_transactions():
        os.nice(os.nice(0) + 5)
        if insufficient_funds_accounts:
            log("[*] Starting insufficient funds transactions...")
            with ThreadPoolExecutor(max_workers=threads/3) as insufficient_executor:
                insufficient_executor.map(
                    lambda acct: send_transactions_for_account(
                        "Insufficient", w3, acct, to_address, txs_per_account, gas_price_wei, 1000, dry_run,
                        True, False
                    ),
                    (acct for acct in insufficient_funds_accounts)
                )

    # Start each thread pool in a separate thread
    valid_thread = Thread(target=run_valid_transactions)
    ddos_thread = Thread(target=run_ddos_pending_transactions)
    insufficient_thread = Thread(target=run_insufficient_funds_transactions)

    # Start all threads
    valid_thread.start()
    ddos_thread.start()
    insufficient_thread.start()

    # Wait for all threads to complete
    valid_thread.join()
    ddos_thread.join()
    insufficient_thread.join()

    log("[*] All thread pools completed.")


def main():
    parser = argparse.ArgumentParser(description="Ethereum mempool stress tester")
    parser.add_argument('--rpc-url', required=True, help='Ethereum RPC URL')
    parser.add_argument('--genesis-private-key', required=True, help='Private key of funding (genesis) account')
    parser.add_argument('--account-count', type=int, default=10, help='Number of new accounts to create')
    parser.add_argument('--txs-per-account', type=int, default=20, help='Number of transactions per account')
    parser.add_argument('--transfer-amount', type=float, default=1000000.0, help='Amount of ETH to fund each account')
    parser.add_argument('--gas-price', type=int, default=30_000_000_000, help='Gas price in wei')
    parser.add_argument('--tx-value', type=float, default=5, help='Value of each stress tx in ETH')
    parser.add_argument('--threads', type=int, default=10, help='Number of concurrent threads')
    parser.add_argument('--dry-run', action='store_true', help='Print actions without sending transactions')
    parser.add_argument('--ddos-pending', action='store_true', help='Enable DDoS with pending transactions (nonce one-off)')
    parser.add_argument('--ddos-insufficient-funds', action='store_true', help='Enable DDoS with insufficient funds')
    parser.add_argument('--send-valid', action='store_true', help='Send valid transactions during DDoS')
    args = parser.parse_args()

    setup_logging("mempool_flood.log")

    log(f"[*] args: {args}")

    w3 = Web3(HTTPProvider(args.rpc_url))
    if not args.dry_run and not w3.is_connected():
        raise RuntimeError("Web3 is not connected to RPC")

    genesis_account = Account.from_key(args.genesis_private_key)
    genesis_address = to_checksum_address(genesis_account.address)
    log(f"[*] Genesis account address: {genesis_address}")
    log(f"[*] Generating accounts for each transaction type...")

    # Accounts for valid transactions
    valid_accounts = []
    if args.send_valid:
        valid_accounts = [generate_ecdsa_account() for _ in range(args.account_count)]
        log(f"[*] Generated {len(valid_accounts)} accounts for valid transactions")
        log(f"[*] Funding accounts for valid transactions...")
        fund_accounts(w3, genesis_account, valid_accounts, args.transfer_amount, args.gas_price, args.dry_run)

    # Accounts for DDoS pending transactions
    ddos_pending_accounts = []
    if args.ddos_pending:
        ddos_pending_accounts = [generate_ecdsa_account() for _ in range(args.account_count)]
        log(f"[*] Generated {len(ddos_pending_accounts)} accounts for DDoS pending transactions")
        log(f"[*] Funding accounts used for pending transactions...")
        fund_accounts(w3, genesis_account, ddos_pending_accounts, args.transfer_amount, args.gas_price, args.dry_run)

    # Accounts for insufficient funds transactions
    insufficient_funds_accounts = []
    if args.ddos_insufficient_funds:
        insufficient_funds_accounts = [generate_ecdsa_account() for _ in range(args.account_count)]
        log(f"[*] Generated {len(insufficient_funds_accounts)} accounts for insufficient funds transactions")
        log(f"[*] Funding accounts used for insufficient funds...")
        fund_accounts(w3, genesis_account, insufficient_funds_accounts, 1, args.gas_price, args.dry_run)

    log(f"[*] Stressing mempool...")
    stress_send_transactions(
        w3=w3,
        valid_accounts=valid_accounts,
        ddos_pending_accounts=ddos_pending_accounts,
        insufficient_funds_accounts=insufficient_funds_accounts,
        to_address=genesis_address,
        txs_per_account=args.txs_per_account,
        gas_price_wei=args.gas_price,
        value_eth=args.tx_value,
        threads=args.threads,
        dry_run=args.dry_run,
    )

    log(f"[*] Mempool stress test completed.")


if __name__ == '__main__':
    main()
