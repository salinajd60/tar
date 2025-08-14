# Submitting transactions in Somnia

Somnia has two different methods to submit a transaction: **native mode** and **ethereum mode**.

Crucially, all transactions operate on the same state, no matter which mode was used to submit it.
Different users could choose to use different modes for their transactions, all interacting with the same
contracts.

## Native mode

In native mode, transactions are signed using an interactive process unique to Somnia. Transactions
are encoded using a custom, highly optimised format. They are then signed using both ECDSA
and BLS private keys, as part of Somnia's transaction batching flow.

This is the cheapest method to submit a transaction, but requires the use of dedicated Somnia RPCs to use.

### Submitting a native mode transaction

#### Using the Somnia client SDK

The easiest way to submit a native mode transaction, is by using the [Somnia client SDK](TODO). This client SDK
performs all necessary steps for you.

#### Manually

If you do not wish to use the Somnia client SDK, these are the steps to submit a native
mode transaction manually (these are the exact steps the client SDK uses internally):

1. Encode your transaction using Somnia's `smash` format.
2. Hash the transaction using the `BLAKE3` hash.
3. Sign this transaction hash using the `ECDSA` scheme. (TODO link actual curve).
4. Submit the transaction and the ECDSA signature using the `somnia_submitSomniaTransaction` RPC. (TODO code snippet)
5. This RPC will place your transaction into a "transaction batch", along with many other transactions.
   The Somnia node builds all of these transactions into a Merkle tree, and responds to the
   `somnia_submitSomniaTransaction` RPC with the root hash of this Merkle tree, along with a Merkle proof
   that that Merkle tree contains only the transactions from your address which you have submitted.
6. After validating this proof, you now know that only transactions which you wish to submit are
   included in this transaction batch.
7. You then sign the Merkle root of the transaction batch, using the BLS signature scheme, with the BLS
   private key which has been previously linked to your account.
8. You then submit this "merkle signature" via the `somnia_submitMerkleBatchSignature` RPC.
9. If you submit the merkle signature in time, your transaction will use your Merkle signature, instead of
   the ECDSA signature you submitted in step 3. This will mean you are charged less gas.
10. If you do not submit the merkle signature in time, or you choose to stop after step (4), your transaction
   will still be submitted, but you will be charged a higher gas fee, as your transaction is using the
   ECDSA signature.

## Ethereum mode

In Ethereum mode, the transaction flow is identical to Ethereum. Transactions are encoded
using the same RLP format that Ethereum uses, they are signed using the same hash and signature scheme as
Ethereum (`Keccak256` and `ECDSA`), and they are submitted via the same RPC as Ethereum (`eth_sendRawTransaction`).

For these reasons, this mode is fully compatible with existing Ethereum wallets and client frameworks,
you simply change the RPC URL.

You do, however, get charged more gas per transaction to use this mode, as you are not making use of
Somnia's accelerated transaction batching scheme.