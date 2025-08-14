#pragma once

#include "somnia/crypto/bls.h"
#include "somnia/crypto/crypto.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/execution_state.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_merkle_tree.h"

namespace somnia {

// User transactions can be optionally batched into a `TransactionBatch`, and submitted together.
//
// The batch exists in order to aggregate the BLS signatures of each transaction in the batch,
// saving bandwidth and CPU, described below:
//
// If a number of public keys are all signing the same message, and you are using the BLS signature
// scheme, you can verify the signatures from all of those public keys in a similar time to just one
// signature.
//
// Somnia uses this type of aggregate cryptography to include an optional mechanism to submit
// batches of transactions, where the cost to verify the signatures of all transactions in the
// batch is similar to the cost of verifying just one transaction. Using large batches, this
// reduces the cost of signature verification by many orders of magnitude.
//
// The challenge with this method though, is how do you get users to sign the same message, when all
// of their transactions are different? Somnia solves this problem by defining each batch of
// transactions as a Merkle tree, with the users in the batch then all signing the root of that
// Merkle tree.
//
// This process is as follows:
//
// 1. Alice submits her transaction to a transaction batching service. She submits the transaction
//    along with a ECDSA signature of only that transaction (the "non Merkle signature").
// 2. Bob submits his transaction to the same transaction batching service, including his
//    transaction and his non merkle signature.
// 3. The transaction batching service periodically 'finalises' the current batch, sorting all
//    transactions by their sending account, and building a Merkle tree out of all transaciton
//    hashes in the batch.
// 4. The transaction batching service then responds to both Alice and Bob with the Merkle root of
//    the transaction batch, along with the Merkle proofs for all of their respective transactions,
//    as well as the Merkle proofs of the neighbouring transactions in the sorted list.
// 5. Alice and Bob can then each locally verify that the transaction batch only includes the
//    transactions from their account which they themselves sent.
// 6. After that verification, Alice and Bob each send another BLS signature of the Merkle root
//    (their "Merkle signatures") back to the transaction batching service.
// 7. The transaction batching service waits a set amount of time for the Merkle signatures of
//    the users in the batch.
// 8. The transaction batching service then builds the Merkle aggregate BLS signature, aggregating
//    the signatures of the Merkle root from all users who submitted it.
// 9. The transaction batching service then sends the set of transactions, along with the aggregate
//    BLS signature, to a Somnia node for submission.
//
// Assuming most of the users responded with their Merkle signatures, most of the aggregated
// signatures will be over the same message (the Merkle root), meaning they are extremely cheap. For
// users who failed to respond with a Merkle signature, their non Merkle signature will be
// aggregated. This is more expensive to verify (but still compresses extremely well, mentioned
// above in Bandwidth section).
struct TransactionBatchView {
  // For each transaction in the batch, we encode them into this field using smash. This is kept as
  // a non owned byte span, so that once decoded, the transaction data byte spans can refer directly
  // to the memory that decoded this transaction batch.
  ByteSpanConst encoded_transactions;
  // For each transaction which does not have a merkle signature, the transaction index and non
  // merkle signature is included here.
  std::vector<std::pair<std::uint64_t, ecdsa::Signature>> non_merkle_signatures;
  // The aggregate signature for all BLS merkle signatures.
  Optional<bls::pop::AggregateSignature> merkle_aggregate_signature;
  // The number of transactions in the batch.
  std::uint64_t num_transactions;
  // Validation gas required to validate the batch.
  std::uint64_t validation_gas = {};
  // The merkle root of all transactions in the batch.
  Hash merkle_root;

  std::size_t NumTransactions() const {
    return num_transactions;
  }

  auto CollectProperties() const {
    return smash::Properties(
        encoded_transactions, non_merkle_signatures, merkle_aggregate_signature, num_transactions,
        smash::Tombstone<uint64_t>(), smash::Tombstone<smash::TombstonedStruct>(), validation_gas,
        merkle_root);
  }

  bool DecodeAndValidateBatch(const ChainParameters& chain_parameters,
                              const LedgerBlockNumber current_ledger_block_number,
                              const SharedWorldState& world_state,
                              Span<TransactionView> transactions) const;

  // When including a transaction in a batch, this is the hash which is added to the Merkle
  // tree, and the hash that needs to be ECDSA signed for the non merkle signatures.
  static Hash GetTransactionHashUsedForSigning(const TransactionView& transaction) {
    return smash::HashMessage<"transaction_in_batch">(
        transaction.transaction_type, transaction.from, transaction.nonce,
        transaction.execution_gas_limit, transaction.to, transaction.value, transaction.data);
  }
};

// This is a helper used to calculate a transaction ID for a transaction in a transaction batch. It
// is used by the transaction batch builder, and the transaction decoder. The caller must guarantee
// `transaction_index` is under 2^16.
TransactionId CalculateTransactionBatchTransactionIdFromMerkleRoot(const Hash& merkle_root,
                                                                   std::uint64_t transaction_index);
TransactionId
CalculateTransactionBatchTransactionIdFromTransactionBundleId(const TransactionBundleId& bundle_id,
                                                              std::uint64_t transaction_index);

// This class is responsible for building `TransactionBatch`s. This is an interactive
// process which allows users to submit a signature for the Merkle root of a set of transactions, in
// order to save signature verification gas.
//
// The protocol is described above `TransactionBatch`.
struct TransactionBatchBuilder {
  TransactionBatchBuilder(const ChainParameters& chain_parameters);

  // Only valid transactions and signatures must be added. The caller must also guarantee that the
  // sender has a successfully linked BLS public key. Transactions with the same sender and nonce
  // must not be submitted.
  void AddTransaction(const TransactionView& transaction,
                      const ecdsa::Signature& non_merkle_signature);
  std::size_t NumTransactions() const;
  // The batch can then be finalised, which creates a merkle tree, whose root users can sign and
  // submit in order to be included in the optimised signature.
  void Finalise();
  // After finalisation, the merkle tree can be used to get proofs to send each client to convince
  // them they can safely sign the entire tree.
  const TransactionMerkleTree& GetFinalisedMerkleTree() const;
  std::uint64_t GetNumMerkleSignaturesRemaining() const;
  std::uint64_t GetNumMerkleSignaturesReceived() const;
  // After finalisation, users who have submitted transactions in this batch can submit a signature
  // of the Merkle tree of all transactions in the batch, effectively signing all of the
  // transactions. They will require proof that they know and approve of the only transactions in
  // the batch sent by them, as they are the only transactions which are impacted by their
  // signature.
  void SubmitMerkleSignature(const Address& account, const bls::pop::Signature& merkle_signature);
  // Then finally we can build the transaction batch, optimising the aggregate signatures if
  // possible.
  //
  // The `TransactionBatchView` memory is valid as long as this builder lives.
  TransactionBatchView BuildBatchView(const SharedWorldState& world_state);

private:
  struct TransactionData {
    Address transaction_sender;
    std::uint64_t transaction_nonce;
    Hash transaction_signed_hash;
    std::uint64_t transaction_validation_gas_cost_if_ecdsa_signed;
    std::vector<std::uint8_t> encoded_transaction_bundle;
    ecdsa::Signature non_merkle_signature;
  };

  struct ReceivedMerkleSignatures {
    SmallVector<bls::pop::Signature, 1> merkle_signatures;
  };

  ChainParameters chain_parameters;
  std::vector<TransactionData> transactions;
  Optional<TransactionMerkleTree> transaction_merkle_tree;
  UnorderedSet<HashableAddress> merkle_signatures_remaining;
  UnorderedMap<HashableAddress, ReceivedMerkleSignatures> merkle_signatures;
  // When we call `BuildBatch`, we return a `TransactionBatchView` which holds a view into this
  // vector.
  std::vector<std::uint8_t> built_batch_encoded_transactions;
  bool finalised = false;

  // This will remove any merkle signatures which are invalid.
  Optional<bls::pop::AggregateSignature>
  VerifyAllMerkleSignatures(const SharedWorldState& world_state);
};

}  // namespace somnia