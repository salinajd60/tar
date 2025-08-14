#include "somnia/node/transaction_sender_actor.h"

#include "somnia/state/transaction_encoding.h"

namespace somnia {

TransactionSenderActor::TransactionSenderActor(NodeActorManager& node_actor_manager,
                                               const ChainParameters& chain_parameters,
                                               ExecutionTaskQueue& execution_task_queue,
                                               mempool::Mempool& mempool,
                                               const crypto::PrivateKeys& our_private_keys)
: Actor("txn_sender", 1024)
, node_actor_manager{node_actor_manager}
, chain_parameters{chain_parameters}
, execution_task_queue{execution_task_queue}
, mempool{mempool}
, our_private_keys{our_private_keys} {}

void TransactionSenderActor::ProcessInput(TransactionSenderActorInput&& input) {
  Match(std::move(input), [&](TransactionSenderSendUnreliableTransaction&& message) {
    // This must only be called for transactions from this node.
    RELEASE_ASSERT(message.transaction.from == our_private_keys.GetAddress());

    // Load this account's transaction nonce asynchronously.
    execution_task_queue.QueueTask(
        "transaction_sender",
        [this, transaction = std::move(message.transaction)](const WorldState& world_state,
                                                             TransactionExecutor&) mutable {
          // Load our current account nonce.
          Optional<ExecutionAccountState> our_account_state =
              world_state.account_state.GetWithoutModifyingDatabase(our_private_keys.GetAddress());
          std::uint64_t account_nonce =
              our_account_state ? our_account_state->account_transaction_nonce : 0;

          // And set this on the transaction.
          transaction.nonce = account_nonce;

          // And return a function to submit the transaction to the mempool. This will be called on
          // the API server thread (which is responsible for draining the result of the execution
          // task queue).
          return [this, transaction = std::move(transaction)] {
            // Encode and sign the transaction.
            std::vector<std::uint8_t> encoded_transaction;
            TransactionBundleEncoder::EncodeAndSignSingleTransaction(
                chain_parameters, transaction, our_private_keys.GetECDSAPrivateKey(),
                encoded_transaction);
            spdlog::info(
                "TransactionSenderActor submitting own transaction {} with hash {} to the mempool.",
                transaction, TransactionBundleDecoder::GetSingleTransactionId(encoded_transaction));

            // And submit this to the mempool.
            mempool.AddNonBatchedTransaction(
                mempool::AnyThread{}, encoded_transaction,
                [transaction_nonce =
                     transaction.nonce](auto, mempool::MempoolResult<void> submission_result) {
                  spdlog::info(
                      "TransactionSenderActor added transaction with nonce {} to mempool with "
                      "result {}",
                      transaction_nonce, submission_result);
                });
          };
        });
  });
}

}  // namespace somnia