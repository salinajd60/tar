#pragma once

#include "mempool_block_creator.h"
#include "mempool_transaction_batch_builder.h"
#include "mempool_transaction_validator.h"
#include "somnia/data_chains/data_chain_id.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/logging.h"
#include "somnia/mempool/mempool_transaction_queue.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/state/transaction.h"

namespace somnia::mempool {

// In Somnia, every validator is constantly running their own data chain. Any transactions this
// validator receives, either from the API or from non-validators, are able to be placed onto the
// validators own data chain.
//
// This class manages the entire mempool for a validator node, including the validation of all
// transactions coming in, to holding the queue of pending transactions, to creating new data chain
// blocks out of currently executable transactions.
//
// Validators are also able to make transaction batches out of received transactions. This is a
// Somnia specific submission process described in `TransactionBatchView`. Only validators build
// their own batches, as they know they are making a best effort to only include executable
// transactions. The `ValidatorMempool` runs a separate `MempoolBlockCreator` for batched and
// non-batched transactions, and it passes "blocks" of batch transactions to the
// `MempoolTransactionBatchBuilder` to collect the right signatures to ultimately build the
// transaction batches. When it creates a data chain block, it combines non-batched transactions
// with the transaction batches themselves.
//
struct ValidatorMempool {
  ValidatorMempool(const ChainParameters& chain_parameters, const SharedWorldState& world_state,
                   MempoolCallbackProcessor& callback_processor, const Address& our_address,
                   PeerNetworkTransportInterface& peer_network_transport)
  : chain_parameters{chain_parameters}
  , protocol_outgoing_router{our_address, peer_network_transport}
  , callback_processor{callback_processor}
  , non_batched_block_creator{"non_batched",
                              chain_parameters,
                              our_address,
                              callback_processor,
                              chain_parameters.local_parameters.data_chain_block_creation_interval,
                              FrontendResources{
                                  chain_parameters.local_parameters
                                      .target_maximum_validation_gas_per_data_chain_block,
                                  0,
                                  chain_parameters.local_parameters
                                      .target_maximum_data_chain_block_uncompressed_bytes},
                              world_state}
  , batched_block_creator{"batched",
                          chain_parameters,
                          our_address,
                          callback_processor,
                          chain_parameters.local_parameters
                              .transaction_batcher_transaction_expiry_time,
                          FrontendResources{
                              chain_parameters.local_parameters
                                  .target_maximum_validation_gas_per_data_chain_block,
                              0,
                              chain_parameters.local_parameters
                                  .target_maximum_data_chain_block_uncompressed_bytes},
                          world_state}
  , transaction_batch_builder{chain_parameters, our_address, world_state, callback_processor} {}

  void AddTransaction(AnyThread thread, MempoolTransaction transaction) {
    if (NumQueuedTransactions(thread) >
        chain_parameters.local_parameters.mempool_parameters.max_num_transactions_in_mempool) {
      // There are too many transactions in the mempool. Drop this transaction.
      callback_processor.RunSubmissionCallback(AnyThread{}, transaction,
                                               MempoolStatusCode::MEMPOOL_FULL);
      return;
    }

    if (transaction.is_batched_transaction &&
        !chain_parameters.protocol_parameters.allow_transaction_batches) {
      // Transaction batches are not supported, so this node should never allow batched
      // transactions. This will stop the node creating any transaction batches.
      callback_processor.RunSubmissionCallback(thread, transaction,
                                               MempoolStatusCode::INVALID_TRANSACTION);
      return;
    }

    if (transaction.is_batched_transaction) {
      batched_block_creator.AddTransaction(thread, std::move(transaction));
    } else {
      non_batched_block_creator.AddTransaction(thread, std::move(transaction));
    }
  }

  std::uint64_t NumQueuedTransactions(AnyThread thread) const {
    return batched_block_creator.NumQueuedTransactions(thread) +
        non_batched_block_creator.NumQueuedTransactions(thread);
  }

  void SubmitMerkleRoot(AnyThread thread, SignMerkleRootResponse response) {
    transaction_batch_builder.SubmitMerkleSignature(thread, std::move(response));
  }

  void ReceivedMessage(ProposerThread, const Address& from,
                       SendMempoolTransactionRequestMessage message) {
    // We have received a request from a peer to add this message to our mempool.
    MempoolTransaction mempool_transaction;
    mempool_transaction.encoded_transaction_data = std::move(message.encoded_transaction_data);
    mempool_transaction.is_batched_transaction = message.is_batched_transaction;
    mempool_transaction.submission_callback = [](auto, auto) {};
    if (message.is_batched_transaction) {
      // This is a batched transaction. Add a callback to forward any merkle root signature request
      // back to the non-validator who sent this message.
      mempool_transaction.sign_merkle_root_request_callback =
          [this, from, non_validator_transaction_id = message.non_validator_transaction_id](
              ProposerThread, SignMerkleRootRequest request) {
            ForwardSignMerkleRootRequestMessage response;
            response.non_validator_transaction_id = non_validator_transaction_id;
            response.request = std::move(request);
            protocol_outgoing_router.SendMessageToPeer<MempoolMessage>(from, response);
          };
    }
    AddTransaction(AnyThread{}, std::move(mempool_transaction));
  }

  void ReceivedMessage(ProposerThread, const Address&,
                       ForwardSignMerkleRootResponseMessage message) {
    // A client has submitted a merkle root via a non-validator. Send this on to the transaction
    // batcher.
    transaction_batch_builder.SubmitMerkleSignature(AnyThread{}, message.response);
  }

  // We do not need to action this messages as they are sent to non-validators.
  void ReceivedMessage(ProposerThread, const Address&, ForwardSignMerkleRootRequestMessage) {}

  // This must be frequently called by each of the backend validator shards. This will return false
  // if there was no work to do.
  bool TickValidatorShard(ValidationThread thread, std::size_t validator_index) {
    bool did_work = non_batched_block_creator.TickValidatorShard(thread, validator_index);
    did_work = batched_block_creator.TickValidatorShard(thread, validator_index) || did_work;
    return did_work;
  }

  // This must be frequently called by the execution core, with the latest world state. This will
  // return false if there was no work to do.
  bool TickExecutionCore(ExecutionThread thread, const WorldState& world_state, bool during_yield) {
    bool did_work = non_batched_block_creator.TickExecutionCore(thread, world_state, during_yield);
    did_work =
        batched_block_creator.TickExecutionCore(thread, world_state, during_yield) || did_work;
    return did_work;
  }

  // This must be frequently called by the proposer core.
  void TickProposerThread(ProposerThread thread) {
    // Move the new batches from the batched block creator into the transaction batch builder.
    while (transaction_batch_builder.CanAddAnotherBatch()) {
      auto new_batch = batched_block_creator.TryPopCreatedBlock(thread);
      if (!new_batch || new_batch->first.empty()) {
        // There is no new batch or the batch is empty.
        break;
      } else {
        // Add this batch into the batch builder.
        transaction_batch_builder.AddTransactionBatch(thread, std::move(new_batch->first));
      }
    }

    // And then tick the transaction batch builder.
    transaction_batch_builder.Tick(thread);

    // And flush the outgoing messages.
    protocol_outgoing_router.FlushMessages();
  }

  // This will return std::nullopt if the enqueued block creation resulted in an empty block.
  Optional<std::pair<FrontendResources, std::vector<std::uint8_t>>>
  TryPopCreatedDataChainBlock(ProposerThread thread) {
    if (!data_chain_blocks_from_previous_epoch.empty()) {
      // There is still a data chain block that was not committed in the previous epoch. Pop this
      // block instead, and wait for it to be committed.
      PendingDataChainBlock pending_block =
          std::move(data_chain_blocks_from_previous_epoch.front());
      data_chain_blocks_from_previous_epoch.pop_front();
      data_chain_blocks_waiting_to_be_committed.emplace_back(pending_block);
      return std::make_pair(pending_block.block_frontend_resources,
                            std::move(pending_block.encoded_block_data));
    }

    // Otherwise see if a non-batched block is ready.
    auto non_batched_block = non_batched_block_creator.TryPopCreatedBlock(thread);
    if (!non_batched_block) {
      // The created non batched block is not ready yet.
      return std::nullopt;
    }

    // The non batched block is ready. Write these non-batched transactions into a new data chain
    // block.
    smash::SmashEncoder block_encoder;
    FrontendResources block_frontend_resources = non_batched_block->second;
    for (const auto& transaction : non_batched_block->first) {
      block_encoder.Write(transaction.encoded_transaction_data);
    }
    RELEASE_ASSERT(block_frontend_resources.uncompressed_bytes == block_encoder.GetBuffer().size());

    // Load the versioned parameters for the current block.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            last_executed_ledger_block_number);

    // Then also include any ready transaction batches.
    FrontendResources target_maximum_resources{
        chain_parameters.local_parameters.target_maximum_validation_gas_per_data_chain_block, 0,
        chain_parameters.local_parameters.target_maximum_data_chain_block_uncompressed_bytes};
    auto& ready_transaction_batches =
        transaction_batch_builder.GetCreatedTransactionBatchQueue(thread);
    while (!ready_transaction_batches.empty()) {
      // Get the frontend resources in the next batch.
      const auto& next_batch = ready_transaction_batches.front();
      FrontendResources batch_frontend_resources;
      batch_frontend_resources.validation_gas = TransactionBundleDecoder::GetValidationGas(
          chain_parameters, versioned_parameters, next_batch);
      batch_frontend_resources.uncompressed_bytes =
          smash::SmashEncoder::GetEncodedSizeForBasicType(next_batch);

      // And see if this will fit into our target.
      if (!(block_frontend_resources + batch_frontend_resources)
               .FitsInLimit(target_maximum_resources)) {
        // This batch does not fit within the target.
        if (block_frontend_resources.uncompressed_bytes > 0) {
          // There are already other transactions in this block, so don't allow this batch.
          break;
        }
      }

      // Add this batch into the block.
      block_encoder.Write(next_batch);
      block_frontend_resources += batch_frontend_resources;
      ready_transaction_batches.pop_front();
    }

    if (block_encoder.GetBuffer().empty()) {
      // This block is empty, so skip creating it.
      return std::nullopt;
    }

    // Pull out the encoded data.
    std::vector<std::uint8_t> encoded_block;
    block_encoder.MoveIntoVector(encoded_block);

    // Add this block as a pending block to be committed.
    PendingDataChainBlock pending_data_chain_block;
    pending_data_chain_block.block_frontend_resources = block_frontend_resources;
    pending_data_chain_block.encoded_block_data = encoded_block;
    data_chain_blocks_waiting_to_be_committed.emplace_back(std::move(pending_data_chain_block));

    // And return this block.
    return std::make_pair(block_frontend_resources, std::move(encoded_block));
  }

  // The proposer must tell the mempool after it has proposed a block, before it could possible
  // reach execution. This lets us know which data chain blocks we have locally proposed and are
  // therefore in our in-flight account tracker (compared to data chain blocks from us which were
  // from a different instance of this node).
  void OnDataChainBlockCreated(ProposerThread, Hash data_chain_block_hash) {
    std::lock_guard guard{pending_proposed_data_chain_blocks_lock};
    pending_proposed_data_chain_blocks.emplace(data_chain_block_hash);
  }

  // This must be called for every created data chain block that ends up getting committed. Any that
  // do not get committed before the next epoch starts will get reproposed.
  void OnDataChainBlockCommitted(ProposerThread, DataChainBlockNumber data_chain_block_number) {
    RELEASE_ASSERT(data_chain_block_number == next_data_chain_block_number_to_commit);
    RELEASE_ASSERT(!data_chain_blocks_waiting_to_be_committed.empty());
    data_chain_blocks_waiting_to_be_committed.pop_front();
    next_data_chain_block_number_to_commit++;
  }

  // This must be called for every data chain block that gets executed on our own data chain,
  // including all transactions and receipts. This must be called on the execution core.
  void OnOurDataChainBlockExecuted(ExecutionThread thread, const Hash& data_chain_block_hash,
                                   ByteSpanConst encoded_block_data,
                                   Span<const TransactionView> transactions,
                                   Span<const TransactionReceipt> receipts) {
    {
      std::lock_guard guard{pending_proposed_data_chain_blocks_lock};
      if (!pending_proposed_data_chain_blocks.contains(data_chain_block_hash)) {
        // This process has not proposed this data chain block, meaning we should not apply the
        // result of execution to our in-flight account tracker.
        return;
      } else {
        // This process proposed this data chain block. Remove it from the pending map and apply to
        // our in-flight account tracker.
        pending_proposed_data_chain_blocks.erase(data_chain_block_hash);
      }
    }

    // Decode the block, notifying the appropriate block creators that their transactions have been
    // executed.
    ByteSpanConst encoded_transaction_bundle;
    smash::SmashDecoder block_decoder{encoded_block_data};
    std::uint64_t num_transactions_decoded = 0;
    while (block_decoder.BytesRemaining() > 0) {
      // Decoding must succeed as this is our data chain.
      RELEASE_ASSERT(block_decoder.TryRead(encoded_transaction_bundle));

      if (TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle) ==
          TransactionBundleType::SINGLE_TRANSACTION) {
        // This is a non-batched transaction.
        non_batched_block_creator.TransactionExecuted(
            thread, transactions[num_transactions_decoded], receipts[num_transactions_decoded]);
        num_transactions_decoded++;
      } else {
        // This is a transaction batch.
        std::uint64_t num_transactions =
            TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle);
        RELEASE_ASSERT(num_transactions_decoded + num_transactions <= transactions.size());
        for (std::size_t i = 0; i < num_transactions; i++) {
          batched_block_creator.TransactionExecuted(thread, transactions[num_transactions_decoded],
                                                    receipts[num_transactions_decoded]);
          num_transactions_decoded++;
        }
      }
    }
  }

  void LedgerBlockExecuted(ExecutionThread thread, LedgerBlockNumber ledger_block_number) {
    non_batched_block_creator.LedgerBlockExecuted(thread, ledger_block_number);
    batched_block_creator.LedgerBlockExecuted(thread, ledger_block_number);
    last_executed_ledger_block_number = ledger_block_number;
  }

  void OnEpochStarted(ProposerThread) {
    // When we start a new epoch, we start a new data chain. This means that all data chain blocks
    // created and proposed after the last call to `OnDataChainBlockCommitted` will never be
    // committed (i.e. they were not included in the final block of the previous epoch).
    //
    // The `MempoolBlockCreator`s in this class assume that all added transactions eventually get
    // executed (as they keep a reliable track of in-flight transactions). We therefore must
    // re-propose any blocks which were not committed in the previous epoch.
    spdlog::info(
        "ValidatorMempool carrying forwards {} pending data chain blocks into the next epoch.",
        data_chain_blocks_waiting_to_be_committed.size());
    data_chain_blocks_from_previous_epoch = std::move(data_chain_blocks_waiting_to_be_committed);
    data_chain_blocks_waiting_to_be_committed.clear();

    // And reset the expected data chain number.
    next_data_chain_block_number_to_commit = 0;
  }

private:
  // We keep track of any data chain block that has been proposed but not yet committed, in case we
  // need to re-propose in the next epoch.
  struct PendingDataChainBlock {
    FrontendResources block_frontend_resources;
    std::vector<std::uint8_t> encoded_block_data;
  };

  ChainParameters chain_parameters;
  ProtocolOutgoingRouter protocol_outgoing_router;
  MempoolCallbackProcessor& callback_processor;
  // This block creator gets given all non-batched transactions, and its "blocks" are placed
  // straight into data chain block directly.
  MempoolBlockCreator non_batched_block_creator;
  // This block creator gets given all batched transactions, and its "blocks" become new transaction
  // batches.
  MempoolBlockCreator batched_block_creator;
  // We periodically collect batches of transactions from the `batched_block_creator` and create
  // transaction batches.
  MempoolTransactionBatchBuilder transaction_batch_builder;
  // When a data chain block is created, we store it here until it is committed, in case we need to
  // re-propose it when the epoch changes.
  std::deque<PendingDataChainBlock> data_chain_blocks_waiting_to_be_committed;
  std::deque<PendingDataChainBlock> data_chain_blocks_from_previous_epoch;
  DataChainBlockNumber next_data_chain_block_number_to_commit = 0;
  // This holds the data chain block hashes which this in-memory process has proposed blocks for.
  FastLock pending_proposed_data_chain_blocks_lock;
  UnorderedSet<HashableHash> pending_proposed_data_chain_blocks;
  std::atomic<LedgerBlockNumber> last_executed_ledger_block_number = 0;
};

}  // namespace somnia::mempool