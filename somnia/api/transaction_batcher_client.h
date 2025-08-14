#pragma once

#include "api_client.h"
#include "somnia/crypto/crypto.h"
#include "somnia/state/transaction.h"

namespace somnia::api {

struct TransactionBatcherClient {
  TransactionBatcherClient(const ChainParameters& chain_parameters, APIClient& api_client);
  NON_COPYABLE_OR_MOVABLE(TransactionBatcherClient);

  // The `sender_private_keys` must match `transaction.from`.
  void SubmitTransaction(const TransactionView& transaction,
                         const crypto::PrivateKeys& sender_private_keys,
                         std::function<void(RPCResult<void>)> on_finished);

private:
  struct PendingTransaction {
    crypto::PrivateKeys sender_private_keys;
    MonotonicClock::time_point sent_time;
  };

  ChainParameters chain_parameters;
  APIClient& api_client;
  // This is the keyed by the signed hash of the sent transaction.
  UnorderedMap<HashableHash, PendingTransaction> pending_transactions;

  void ReceivedSignMerkleRootRequest(const mempool::SignMerkleRootRequest& request);
};

}  // namespace somnia::api