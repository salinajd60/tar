#pragma once

#include "somnia/data_chains/data_chain_id.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/logging.h"
#include "somnia/mempool/mempool_common.h"
#include "somnia/state/execution_state.h"
#include "somnia/state/transaction.h"
#include "somnia/transport/peer_network.h"

namespace somnia::mempool {

// Somnia uses a different mempool implementation depending on if the node is currently a validator
// in the epoch or not (as that determines if they can run their own data chain). This class just
// forwards calls to either the validator or the non-validator mempool implementations, and is
// responsible for switching over if the nodes comes in or out of the epoch.
//
// All methods public in this module are annotated with the thread which is able to call it, as the
// mempool has a complex thread-safety setup. See the documentation for `AnyThread` and friends for
// details.
struct Mempool {
  Mempool(const ChainParameters& chain_parameters, const Address& our_address,
          const SharedWorldState& world_state,
          PeerNetworkTransportInterface& peer_network_transport);
  ~Mempool();

  void AddNonBatchedTransaction(AnyThread,
                                std::vector<std::uint8_t> encoded_single_transaction_bundle,
                                MempoolSubmissionCallback submission_callback);
  void AddBatchedTransaction(AnyThread, std::vector<std::uint8_t> encoded_batched_transaction_data,
                             MempoolSubmissionCallback submission_callback,
                             SignMerkleRootRequestCallback sign_merkle_root_request_callback);
  void SubmitMerkleRoot(AnyThread, SignMerkleRootResponse response);
  // This must be frequently called by each of the backend validator shards. This will return false
  // if there was no work to do.
  bool TickValidatorShard(ValidationThread, std::size_t validator_index);
  // This must be frequently called by the execution core, with the latest world state. This will
  // return false if there was no work to do. If `during_yield` is true, the execution core will do
  // required "housekeeping" to process any pending transactions, otherwise it will only do required
  // work and finish as soon as it can.
  bool TickExecutionCore(ExecutionThread, const WorldState& world_state, bool during_yield = true);
  // This must be frequently called by the proposer thread, even when this node is not a validator.
  void TickProposerThread(ProposerThread);
  void ReceivedMessage(ProposerThread, const Address& from, MempoolMessage message);
  Optional<std::pair<FrontendResources, std::vector<std::uint8_t>>>
      TryPopCreatedDataChainBlock(ProposerThread);
  void OnDataChainBlockCreated(ProposerThread, Hash data_chain_block_hash);
  void OnDataChainBlockCommitted(ProposerThread, DataChainBlockNumber data_chain_block_number);
  void OnOurDataChainBlockExecuted(ExecutionThread, const Hash& data_chain_block_hash,
                                   ByteSpanConst encoded_block_data,
                                   Span<const TransactionView> transactions,
                                   Span<const TransactionReceipt> receipts);
  void LedgerBlockExecuted(ExecutionThread, LedgerBlockNumber ledger_block_number);
  // This must be called on a new epoch, whether the node is a validator or not.
  void OnEpochStarted(ProposerThread, const EpochData& epoch_data);

private:
  ChainParameters chain_parameters;
  Address our_address;
  SharedWorldState world_state;
  PeerNetworkTransportInterface& peer_network_transport;
  // This is a reader-writer lock which covers only the creation and destruction of the below
  // mempools, not the mempools themselves.
  std::shared_mutex mempool_lock;
  std::unique_ptr<struct MempoolCallbackProcessor> callback_processor;
  std::unique_ptr<struct ValidatorMempool> validator_mempool;
  std::unique_ptr<struct NonValidatorMempool> non_validator_mempool;
};

}  // namespace somnia::mempool