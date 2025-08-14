#include "somnia/mempool/mempool.h"

#include "mempool_block_creator.h"
#include "mempool_transaction_validator.h"
#include "non_validator_mempool.h"
#include "somnia/data_chains/data_chain_id.h"
#include "somnia/lib/logging.h"
#include "somnia/mempool/mempool_transaction_queue.h"
#include "somnia/state/transaction.h"
#include "validator_mempool.h"

namespace somnia::mempool {

inline GaugeMetric<std::uint64_t> kNumTransactionsInMempool{"mempool_num_transactions"};
inline PerTaggedVariantMetric<MempoolMessage, ThreadUnsafeCounterMetric<std::uint64_t>>
    kReceivedMessages{"mempool_received_messages"};

Mempool::Mempool(const ChainParameters& chain_parameters, const Address& our_address,
                 const SharedWorldState& in_world_state,
                 PeerNetworkTransportInterface& peer_network_transport)
: chain_parameters{chain_parameters}
, our_address{our_address}
, world_state{in_world_state}
, peer_network_transport{peer_network_transport} {
  // Create the callback processor.
  callback_processor = std::make_unique<MempoolCallbackProcessor>();

  // Start with a non validator mempool. This will get switched over if an epoch starts that we
  // are in.
  non_validator_mempool = std::make_unique<NonValidatorMempool>(
      chain_parameters, our_address, peer_network_transport, world_state, *callback_processor);
}

Mempool::~Mempool() = default;

void Mempool::AddNonBatchedTransaction(AnyThread thread,
                                       std::vector<std::uint8_t> encoded_single_transaction_bundle,
                                       MempoolSubmissionCallback submission_callback) {
  std::shared_lock guard{mempool_lock};
  MempoolTransaction mempool_transaction;
  mempool_transaction.encoded_transaction_data = std::move(encoded_single_transaction_bundle);
  mempool_transaction.is_batched_transaction = false;
  mempool_transaction.submission_callback = std::move(submission_callback);
  if (validator_mempool) {
    validator_mempool->AddTransaction(thread, std::move(mempool_transaction));
  } else {
    non_validator_mempool->AddTransaction(thread, std::move(mempool_transaction));
  }
}

void Mempool::AddBatchedTransaction(
    AnyThread thread, std::vector<std::uint8_t> encoded_batched_transaction_data,
    MempoolSubmissionCallback submission_callback,
    SignMerkleRootRequestCallback sign_merkle_root_request_callback) {
  std::shared_lock guard{mempool_lock};
  MempoolTransaction mempool_transaction;
  mempool_transaction.encoded_transaction_data = std::move(encoded_batched_transaction_data);
  mempool_transaction.is_batched_transaction = true;
  mempool_transaction.submission_callback = std::move(submission_callback);
  mempool_transaction.sign_merkle_root_request_callback =
      std::move(sign_merkle_root_request_callback);
  if (validator_mempool) {
    validator_mempool->AddTransaction(thread, std::move(mempool_transaction));
  } else {
    non_validator_mempool->AddTransaction(thread, std::move(mempool_transaction));
  }
}

void Mempool::SubmitMerkleRoot(AnyThread thread, SignMerkleRootResponse response) {
  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    validator_mempool->SubmitMerkleRoot(thread, std::move(response));
  } else {
    non_validator_mempool->SubmitMerkleRoot(thread, std::move(response));
  }
}

bool Mempool::TickValidatorShard(ValidationThread thread, std::size_t validator_index) {
  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    return validator_mempool->TickValidatorShard(thread, validator_index);
  } else {
    return non_validator_mempool->TickValidatorShard(thread, validator_index);
  }
}

bool Mempool::TickExecutionCore(ExecutionThread thread, const WorldState& world_state,
                                bool during_yield) {
  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    return validator_mempool->TickExecutionCore(thread, world_state, during_yield);
  } else {
    return non_validator_mempool->TickExecutionCore(thread, world_state);
  }
}

void Mempool::TickProposerThread(ProposerThread thread) {
  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    validator_mempool->TickProposerThread(thread);
  } else {
    non_validator_mempool->TickProposerThread(thread);
  }

  // And fire the callbacks.
  callback_processor->ProcessCallbacks(thread);

  // And update the metrics.
  if (validator_mempool) {
    kNumTransactionsInMempool.Set(validator_mempool->NumQueuedTransactions(AnyThread{}));
  } else {
    kNumTransactionsInMempool.Set(non_validator_mempool->NumQueuedTransactions(AnyThread{}));
  }
}

void Mempool::ReceivedMessage(ProposerThread thread, const Address& from, MempoolMessage message) {
  std::shared_lock guard{mempool_lock};
  kReceivedMessages.Get(message).Increment();
  if (validator_mempool) {
    Match(
        std::move(message),
        [](TaggedVariantUnknownValue&&) {
          // Drop unknown messages.
        },
        [&](auto&& m) { validator_mempool->ReceivedMessage(thread, from, std::move(m)); });
  } else {
    Match(
        std::move(message),
        [](TaggedVariantUnknownValue&&) {
          // Drop unknown messages.
        },
        [&](auto&& m) { non_validator_mempool->ReceivedMessage(thread, from, std::move(m)); });
  }
}

Optional<std::pair<FrontendResources, std::vector<std::uint8_t>>>
Mempool::TryPopCreatedDataChainBlock(ProposerThread thread) {
  std::shared_lock guard{mempool_lock};
  RELEASE_ASSERT(validator_mempool);
  return validator_mempool->TryPopCreatedDataChainBlock(thread);
}

void Mempool::OnDataChainBlockCreated(ProposerThread thread, Hash data_chain_block_hash) {
  std::shared_lock guard{mempool_lock};
  RELEASE_ASSERT(validator_mempool);
  return validator_mempool->OnDataChainBlockCreated(thread, data_chain_block_hash);
}

void Mempool::OnDataChainBlockCommitted(ProposerThread thread,
                                        DataChainBlockNumber data_chain_block_number) {
  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    validator_mempool->OnDataChainBlockCommitted(thread, data_chain_block_number);
  }
}

void Mempool::OnOurDataChainBlockExecuted(ExecutionThread thread, const Hash& data_chain_block_hash,
                                          ByteSpanConst encoded_block_data,
                                          Span<const TransactionView> transactions,
                                          Span<const TransactionReceipt> receipts) {
  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    validator_mempool->OnOurDataChainBlockExecuted(thread, data_chain_block_hash,
                                                   encoded_block_data, transactions, receipts);
  }
}

void Mempool::LedgerBlockExecuted(ExecutionThread thread, LedgerBlockNumber ledger_block_number) {
  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    validator_mempool->LedgerBlockExecuted(thread, ledger_block_number);
  } else if (non_validator_mempool) {
    non_validator_mempool->LedgerBlockExecuted(thread, ledger_block_number);
  }
}

void Mempool::OnEpochStarted(ProposerThread thread, const EpochData& epoch_data) {
  // Determine if we are in this epoch, and ensure we are running the correct mempool. Note that
  // this will flush all mempool transactions when a node swaps in or out of the epoch.
  bool requires_mempool_change;
  {
    std::shared_lock guard{mempool_lock};
    requires_mempool_change =
        epoch_data.IsInCommittee(our_address) != (validator_mempool.get() != nullptr);
  }
  if (requires_mempool_change) {
    // Take a write lock.
    std::unique_lock guard{mempool_lock};

    // And update the mempools.
    if (epoch_data.IsInCommittee(our_address)) {
      non_validator_mempool.reset();
      validator_mempool = std::make_unique<ValidatorMempool>(
          chain_parameters, world_state, *callback_processor, our_address, peer_network_transport);
    } else {
      validator_mempool.reset();
      non_validator_mempool = std::make_unique<NonValidatorMempool>(
          chain_parameters, our_address, peer_network_transport, world_state, *callback_processor);
    }
  }

  std::shared_lock guard{mempool_lock};
  if (validator_mempool) {
    validator_mempool->OnEpochStarted(thread);
  } else {
    non_validator_mempool->OnEpochStarted(thread, epoch_data);
  }
}

}  // namespace somnia::mempool