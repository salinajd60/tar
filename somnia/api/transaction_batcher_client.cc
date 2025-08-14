#include "somnia/api/transaction_batcher_client.h"

#include "handlers/somnia_api_handlers.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/crypto/bls.h"
#include "somnia/lib/common_basic.h"
#include "somnia/state/transaction_batch.h"
#include "somnia/state/transaction_encoding.h"
#include "somnia/state/transaction_merkle_tree.h"

#include <vector>

namespace somnia::api {

inline ThreadSafeCounterMetric<std::int64_t> kNumTransactionsSent{
    "transaction_batcher_num_transactions_sent"};

TransactionBatcherClient::TransactionBatcherClient(const ChainParameters& chain_parameters,
                                                   APIClient& api_client)
: chain_parameters{chain_parameters}, api_client{api_client} {
  // Add an event handler to the API client for merkle root requests coming from calls to
  // `somnia_submitBatchedTransaction`.
  api_client.AddEventHandler<APISubmitBatchedTransactionRPCHandler>(
      [this](json::HexEncodedBytes encoded_merkle_sign_request) {
        // Deserialise the request.
        mempool::SignMerkleRootRequest sign_request;
        if (!smash::DeserialiseFromBuffer(encoded_merkle_sign_request, sign_request)) {
          spdlog::warn("TransactionBatcherClient received invalid merkle sign request: {}",
                       encoded_merkle_sign_request.data);
          return;
        }

        // And then process the request.
        ReceivedSignMerkleRootRequest(sign_request);
      });
}

void TransactionBatcherClient::SubmitTransaction(const TransactionView& transaction,
                                                 const crypto::PrivateKeys& sender_private_keys,
                                                 std::function<void(RPCResult<void>)> on_finished) {
  // Make sure this is the correct private keys.
  RELEASE_ASSERT(sender_private_keys.GetAddress() == transaction.from);

  if (pending_transactions.size() > 128 * 1024) {
    // This client holds onto transactions that it has sent in order to be able to sign the merkle
    // roots when it is requested to. If the node for whatever reason does not come back with the
    // merkle signature request, these will stay around. The merkle signing is an optimisation, so
    // in this case we just clear all pending transactions if they get too much.
    pending_transactions.clear();
  }

  // And calculate the transaction batch hash that we need to sign.
  Hash signed_transaction_hash =
      TransactionBatchView::GetTransactionHashUsedForSigning(transaction);

  // Then sign the transaction.
  ecdsa::Signature non_merkle_signature =
      ecdsa::CreateSignature(signed_transaction_hash, sender_private_keys.GetECDSAPrivateKey());

  // Remember this transaction.
  PendingTransaction pending_transaction;
  pending_transaction.sender_private_keys = sender_private_keys;
  pending_transaction.sent_time = MonotonicClock::now();
  pending_transactions.emplace(signed_transaction_hash, std::move(pending_transaction));
  kNumTransactionsSent.Increment();

  // Submit the transaction.
  mempool::BatchedTransactionData request;
  request.transaction = transaction;
  request.non_merkle_signature = non_merkle_signature;
  api_client.SubmitBatchedTransaction(
      request,
      [this, signed_transaction_hash,
       on_finished = std::move(on_finished)](RPCResult<void> result) {
        if (!result) {
          // Submission failed. Remove from the pending transactions.
          pending_transactions.erase(signed_transaction_hash);
        }

        on_finished(std::move(result));
      });
}

void TransactionBatcherClient::ReceivedSignMerkleRootRequest(
    const mempool::SignMerkleRootRequest& request) {
  // This request includes a proof that the given merkle tree only contains a given set of the
  // transactions from a given sender. We need to verify the proof, as well as verify that this
  // sender has locally sent (and therefore approved) of the included transactions.
  //
  // First check that this client has sent all transactions in the proof.
  for (const auto& transaction : request.proof.included_transactions) {
    if (!pending_transactions.contains(transaction.transaction_hash)) {
      // We did not send this transaction, so must not sign this merkle root.
      return;
    }
  }

  // Then load the sender that we are expecting for these transactions. The proof will only pass if
  // all included transactions are from this sender. We can load the sender from any one of the
  // transactions.
  if (request.proof.included_transactions.empty()) {
    // There are no included transactions, so there is nothing to sign.
    return;
  }
  Address sender_address = request.proof.included_transactions.front().sender_address;

  // We locally sent all included transactions. Verify the proof itself.
  if (!TransactionMerkleTree::ValidateExhaustiveRangeProof(request.merkle_root, sender_address,
                                                           request.proof)) {
    // This is an invalid proof.
    return;
  }

  // The proof is valid, meaning it is definitely only these included transactions submitted from
  // this sender. We can therefore safely sign the Merkle root, using the BLS key linked to this
  // senders account.
  //
  // Get these private keys by looking up any one of the submitted transactions.
  const auto& sender_private_keys =
      pending_transactions.at(request.proof.included_transactions.front().transaction_hash)
          .sender_private_keys;

  // And sign the Merkle root.
  bls::pop::Signature merkle_signature =
      bls::pop::CreateSignature(request.merkle_root, sender_private_keys.GetBLSPrivateKey());

  // And submit the merkle signature.
  mempool::SignMerkleRootResponse response;
  response.merkle_root = request.merkle_root;
  response.account = sender_address;
  response.merkle_signature = merkle_signature;
  response.builder_address = request.builder_address;
  api_client.SubmitMerkleBatchSignature(response);

  // Then clear the pending transactions for all included transactions.
  for (const auto& transaction : request.proof.included_transactions) {
    pending_transactions.erase(transaction.transaction_hash);
  }
}

}  // namespace somnia::api