#pragma once

#include "somnia/lib/background_task.h"
#include "somnia/mempool/mempool_common.h"
#include "somnia/state/transaction_batch.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::mempool {

inline ThreadUnsafeCounterMetric<std::uint64_t> kNumBatches{"transaction_batcher_num_batches"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kNumTransactions{
    "transaction_batcher_num_transactions"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kNumNonMerkleSignatures{
    "transaction_batcher_num_non_merkle_signatures"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kTransactionBatchLatencyCountCollectingSigs{
    "transaction_batch_latency_counts", {{"stage", "collecting_sigs"}}};
inline ThreadUnsafeCounterMetric<std::uint64_t> kTransactionBatchLatencyCountsNumSamples{
    "transaction_batch_latency_counts_num_samples"};
inline GaugeMetric<std::uint64_t> kNumReadyBatches{"transaction_batcher_num_ready_batches"};

// The `MempoolTransactionBatchBuilder` is responsible for building `TransactionBatchView`s out of a
// set of transactions. It finalises the set of transactions, building the Merkle tree, then
// generates a proof for each unique sender, which can convince them to sign the merkle root. It
// then waits an appropriate amount of time to collecting these merkle signatures, but placing the
// created batch onto the `GetCreatedTransactionBatchQueue`.
//
// Once created, the `ValidatorMempool` then adds the transaction batches onto its data chain
// blocks. This process is not ran on non-validators, who forward the transactions to a validator in
// order to be batched.
struct MempoolTransactionBatchBuilder {
  MempoolTransactionBatchBuilder(const ChainParameters& chain_parameters,
                                 const Address& our_address, const SharedWorldState& world_state,
                                 MempoolCallbackProcessor& callback_processor)
  : chain_parameters{chain_parameters}
  , our_address{our_address}
  , world_state{world_state}
  , callback_processor{callback_processor} {}

  bool CanAddAnotherBatch() const {
    return created_transaction_batches.size() + batches_collecting_signatures.size() <
        chain_parameters.local_parameters.mempool_parameters.max_in_flight_transaction_batches;
  }

  void AddTransactionBatch(ProposerThread, std::vector<MempoolTransaction> transactions) {
    RELEASE_ASSERT(CanAddAnotherBatch());

    // Add these transactions to a new transaction batch builder.
    TransactionBatchBuilder builder{chain_parameters};

    for (const MempoolTransaction& transaction : transactions) {
      // Parse the `BatchedTransactionData` from the transaction, which must succeed as it
      // passed validation.
      RELEASE_ASSERT(transaction.transaction);
      RELEASE_ASSERT(transaction.is_batched_transaction);
      auto transaction_data = smash::DeserialiseFromBufferChecked<BatchedTransactionData>(
          transaction.encoded_transaction_data);

      // And add this to the batch builder.
      builder.AddTransaction(transaction_data.transaction, transaction_data.non_merkle_signature);
    }

    // Then finalise the batch.
    builder.Finalise();

    // Finalising this batch has now built the transaction merkle tree. We need to send a request to
    // each partaking client, proving to them that the transactions they have sent and only those
    // transactions are in this batch, so they can respond with a merkle root.
    //
    // Find all unique senders, along with the transaction index of _any_ transaction they sent.
    // This is because we send the merkle proof to only one of the MempoolTransactions from this
    // sender.
    UnorderedMap<HashableAddress, std::uint64_t> unique_transaction_senders;
    for (std::size_t i = 0; i < transactions.size(); i++) {
      unique_transaction_senders.emplace(transactions[i].transaction->from, i);
    }

    // And then request each unique sender sign this merkle root.
    for (const auto& [sender, any_transaction_index] : unique_transaction_senders) {
      // Create the range proof.
      auto range_proof =
          builder.GetFinalisedMerkleTree().GenerateExhaustiveRangeProofForSender(sender.address);

      // And fire the callback to request to sign this merkle root.
      SignMerkleRootRequest sign_merkle_root_request;
      sign_merkle_root_request.merkle_root = builder.GetFinalisedMerkleTree().GetRoot();
      sign_merkle_root_request.proof = std::move(range_proof);
      sign_merkle_root_request.builder_address = our_address;
      callback_processor.RunSignMerkleRootRequestCallback(
          AnyThread{}, transactions[any_transaction_index], std::move(sign_merkle_root_request));
    }

    // Then create a pending batch from this builder.
    PendingBatch pending_batch;
    pending_batch.builder = std::move(builder);

    // And add this to the set of batches whom we are collecting signatures for.
    batches_collecting_signatures_queue.emplace_back(
        pending_batch.builder->GetFinalisedMerkleTree().GetRoot());
    batches_collecting_signatures.emplace(pending_batch.builder->GetFinalisedMerkleTree().GetRoot(),
                                          std::move(pending_batch));
  }

  void Tick(ProposerThread) {
    // Process any received merkle signatures.
    SignMerkleRootResponse sign_merkle_root_response;
    while (sign_merkle_root_response_queue.try_dequeue(sign_merkle_root_response)) {
      // Lookup the batch.
      auto batch_it = batches_collecting_signatures.find(sign_merkle_root_response.merkle_root);
      if (batch_it == batches_collecting_signatures.end()) {
        // We are no longer collecting signatures for this batch. Drop the signature.
        return;
      }

      // Then submit this signature to the batch.
      batch_it->second.builder->SubmitMerkleSignature(sign_merkle_root_response.account,
                                                      sign_merkle_root_response.merkle_signature);
    }

    // See if we should flush any batches collecting signatures.
    while (!batches_collecting_signatures_queue.empty()) {
      // Look up the batch.
      PendingBatch& batch_builder =
          batches_collecting_signatures.at(batches_collecting_signatures_queue.front());

      if (!TryExpireSignatureCollection(batch_builder)) {
        // We still have to wait for signatures on this batch, and we must process them in order, so
        // stop.
        break;
      }

      // We can finish collecting signatures. Build the actual batch.
      TransactionBatchView finalised_batch_view =
          batch_builder.builder->BuildBatchView(world_state);

      // And add to the metrics.
      spdlog::info(
          "Created new transaction batch with {} transactions and {} non merkle signatures after "
          "{} ms of collecting signatures.",
          finalised_batch_view.NumTransactions(), finalised_batch_view.non_merkle_signatures.size(),
          DurationToUnixMillis(MonotonicClock::now() - batch_builder.start_time));
      kTransactionBatchLatencyCountCollectingSigs.Increment(
          DurationToUnixMillis(MonotonicClock::now() - batch_builder.start_time));
      kTransactionBatchLatencyCountsNumSamples.Increment();
      kNumBatches.Increment();
      kNumTransactions.Increment(finalised_batch_view.NumTransactions());
      kNumNonMerkleSignatures.Increment(finalised_batch_view.non_merkle_signatures.size());

      // Then encode the transaction batch as a transaction bundle.
      std::vector<std::uint8_t> encoded_transaction_bundle;
      TransactionBundleEncoder::EncodeTransactionBatch(finalised_batch_view,
                                                       encoded_transaction_bundle);

      // And add this to our queue of created transaction batches.
      created_transaction_batches.emplace_back(std::move(encoded_transaction_bundle));

      // And remove this batch from the signature collection map.
      batches_collecting_signatures.erase(batches_collecting_signatures_queue.front());
      batches_collecting_signatures_queue.pop_front();
    }

    kNumReadyBatches.Set(created_transaction_batches.size());
  }

  // This can be used to collect the created encoded transaction batch bundles.
  std::deque<std::vector<std::uint8_t>>& GetCreatedTransactionBatchQueue(ProposerThread) {
    return created_transaction_batches;
  }

  void SubmitMerkleSignature(AnyThread, SignMerkleRootResponse response) {
    sign_merkle_root_response_queue.enqueue(std::move(response));
  }

private:
  struct PendingBatch {
    Optional<TransactionBatchBuilder> builder;
    MonotonicClock::time_point start_time = MonotonicClock::now();
    Optional<MonotonicClock::time_point> collecting_signatures_expiry_time;
  };

  ChainParameters chain_parameters;
  Address our_address;
  const SharedWorldState& world_state;
  MempoolCallbackProcessor& callback_processor;
  UnorderedMap<HashableHash, PendingBatch> batches_collecting_signatures;
  std::deque<Hash> batches_collecting_signatures_queue;
  std::deque<std::vector<std::uint8_t>> created_transaction_batches;
  moodycamel::ConcurrentQueue<SignMerkleRootResponse> sign_merkle_root_response_queue;

  bool TryExpireSignatureCollection(PendingBatch& batch_builder) const {
    auto now = MonotonicClock::now();

    if (!batch_builder.collecting_signatures_expiry_time) {
      // This batch does not have an expiry time yet. See if we have reached the proportion of
      // signatures which triggers the expiry.
      std::size_t num_accounts_in_batch = batch_builder.builder->GetNumMerkleSignaturesReceived() +
          batch_builder.builder->GetNumMerkleSignaturesRemaining();
      std::size_t signatures_required_for_expiry = std::floor(
          chain_parameters.local_parameters.transaction_batcher_signature_proportion_to_wait *
          static_cast<double>(num_accounts_in_batch));
      signatures_required_for_expiry =
          std::min<std::size_t>(signatures_required_for_expiry, num_accounts_in_batch);
      if (batch_builder.builder->GetNumMerkleSignaturesReceived() >=
          signatures_required_for_expiry) {
        // We have reached the threshold signatures to trigger the expiry.
        double time_since_start = DurationToDoubleSeconds(now - batch_builder.start_time);
        double time_for_expiry = time_since_start *
            chain_parameters.local_parameters.transaction_batcher_signature_excess_time_multiplier;
        batch_builder.collecting_signatures_expiry_time = batch_builder.start_time +
            std::chrono::duration_cast<MonotonicClock::duration>(std::chrono::duration<double>(
                time_for_expiry));
      }
    }

    if (batch_builder.collecting_signatures_expiry_time &&
        now >= *batch_builder.collecting_signatures_expiry_time &&
        now >= (batch_builder.start_time +
                chain_parameters.local_parameters.transaction_batcher_signature_min_expiry_time)) {
      // The expiry timer has fired.
      return true;
    } else if (batch_builder.builder->GetNumMerkleSignaturesRemaining() == 0) {
      // We have received all of the signatures.
      return true;
    } else if (now >= batch_builder.start_time +
                   chain_parameters.local_parameters
                       .transaction_batcher_signature_max_expiry_time) {
      // We have hit the maximum expiry time.
      return true;
    }

    return false;
  }
};

}  // namespace somnia::mempool