#pragma once

#include "somnia/crypto/bls.h"
#include "somnia/crypto/ecdsa.h"
#include "somnia/state/block.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_merkle_tree.h"

namespace somnia::mempool {

enum class MempoolStatusCode {
  SUCCESS,
  HAS_IN_FLIGHT_TRANSACTIONS,
  ACCOUNT_DOES_NOT_EXIST,
  INSUFFICIENT_BALANCE,
  NONCE_TOO_SMALL,
  NONCE_TOO_LARGE,
  NONCE_NOT_CLOSE_ENOUGH,
  ACCOUNT_ALREADY_LINKED,
  INVALID_TRANSACTION,
  INVALID_SIGNATURE,
  ACCOUNT_NOT_LINKED,
  MEMPOOL_FULL,
  GAS_PRICE_BELOW_BASE_FEE,
  GAS_PRICE_BELOW_DYNAMIC_FEE
};

template <typename T>
using MempoolResult = Result<T, MempoolStatusCode>;

// When a non-validator receives a transaction, it allocates it a local ID to be used to refer to it
// across the protocol.
using MempoolNonValidatorTransactionId = std::uint64_t;

// The mempool has a number of threads which are required to run it. For example the execution core
// has to provide access to the world state, the backend validation cores need to validate
// signatures, etc. These tokens are a way to encode which thread can access which methods.
//
// This is the backend execution thread.
struct ExecutionThread {
  explicit ExecutionThread() = default;
};
// These are the backend validation threads.
struct ValidationThread {
  explicit ValidationThread() = default;
};
// This is the thread responsible for proposing new data chain blocks. In Somnia this is ran by the
// DataChainProposerActor.
struct ProposerThread {
  explicit ProposerThread() = default;
};
// This encodes that any thread can access these methods.
struct AnyThread {
  explicit AnyThread() = default;
};

struct SignMerkleRootRequest {
  // This is the merkle root we are requesting the client to sign.
  Hash merkle_root;

  // And this is the proof which allows the client to verify which of their transactions are in this
  // batch.
  TransactionMerkleTree::ExhaustiveRangeProof proof;

  // This is the node address which is building the transaction batch (and who is asking for this
  // signature).
  Address builder_address;

  auto CollectProperties() const {
    return smash::Properties(merkle_root, proof, builder_address);
  }
};

struct SignMerkleRootResponse {
  // This is the merkle root of the batch being signed.
  Hash merkle_root;

  // The account whos linked BLS public key made the signature.
  Address account;

  // And the merkle signature itself.
  bls::pop::Signature merkle_signature;

  // This is the node address which is building the transaction batch (and who is asking for this
  // signature).
  Address builder_address;

  auto CollectProperties() const {
    return smash::Properties(merkle_root, account, merkle_signature, builder_address);
  }
};

// When transactions are submitted, they pass a callback which is fired exactly once with the result
// of the transaction submission. The callback is fired from the proposer thread.
using MempoolSubmissionCallback = std::function<void(ProposerThread, MempoolResult<void>)>;

// When batched transactions are submitted, they also pass a callback which may or may not be fired
// requesting a Merkle signature for the batch that this transaction ended up in. This will only be
// fired for a single transaction from the same sender in each batch. The callback is fired from the
// proposer thread.
using SignMerkleRootRequestCallback = std::function<void(ProposerThread, SignMerkleRootRequest)>;

// This is the data which is submitted from a client for a batched transaction.
struct BatchedTransactionData {
  TransactionView transaction;
  ecdsa::Signature non_merkle_signature;

  auto CollectProperties() const {
    return smash::Properties(transaction, non_merkle_signature);
  }
};

struct MempoolTransaction {
  // For non batched transactions, this is a SINGLE_TRANSACTION bundle. For batched transactions,
  // this is a serialised `BatchedTransactionData`.
  std::vector<std::uint8_t> encoded_transaction_data;
  // If true, this transaction is looking to be included in a transaction batch.
  bool is_batched_transaction = false;
  // This is cleared when the callback has been fired.
  Optional<MempoolSubmissionCallback> submission_callback;
  // This is filled in during transaction validation.
  Optional<TransactionOwned> transaction;
  // For batched transactions, this must be set and it allows the batcher to request merkle
  // signatures from the client who sent this transaction. This will only get fired for _one_
  // transaction sent from each client in each batch. This gets fired on the same thread which
  // processes `submission_callback`.
  Optional<SignMerkleRootRequestCallback> sign_merkle_root_request_callback;
};

// When a non-validator receives a transaction, it sends it to a validator, as only validators can
// run data chains. This is the message we send over the protocol network to do this.
struct SendMempoolTransactionRequestMessage {
  std::vector<std::uint8_t> encoded_transaction_data;
  bool is_batched_transaction = false;
  // This is the local ID the sender node chose for this transaction.
  MempoolNonValidatorTransactionId non_validator_transaction_id;

  auto CollectProperties() const {
    return smash::Properties(encoded_transaction_data, is_batched_transaction,
                             non_validator_transaction_id);
  }
};

// If a non-validator sends a batched transaction to a validator, and the validator would like the
// originating client to sign the merkle root, the validator will send the non-validator this
// message, containing the request they would like to receive.
struct ForwardSignMerkleRootRequestMessage {
  // This is set to the `non_validator_transaction_id` of any transaction in the batch.
  MempoolNonValidatorTransactionId non_validator_transaction_id;
  SignMerkleRootRequest request;

  auto CollectProperties() const {
    return smash::Properties(non_validator_transaction_id, request);
  }
};

// If a non-validator has forwarded a `SignMerkleRootRequest` from a validator to a client, and this
// client then responds, this message will be sent back to the validator which owns the batch.
struct ForwardSignMerkleRootResponseMessage {
  SignMerkleRootResponse response;

  auto CollectProperties() const {
    return smash::Properties(response);
  }
};

using MempoolMessage = TaggedVariant<TaggedElement<SendMempoolTransactionRequestMessage, 1>,
                                     TaggedElement<ForwardSignMerkleRootRequestMessage, 2>,
                                     TaggedElement<ForwardSignMerkleRootResponseMessage, 3>>;

}  // namespace somnia::mempool