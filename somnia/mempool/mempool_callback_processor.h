#pragma once

#include "mempool_common.h"

namespace somnia::mempool {

inline PerEnumMetric<MempoolStatusCode, ThreadUnsafeCounterMetric<std::uint64_t>>
    kSubmissionResults{"mempool_submission_results"};

// This class is able to queue up the submission and signature callbacks from each
// MempoolTransaction, and then fire the callbacks from the proposer thread thread. This is shared
// across any mempool component which needs to run a callback on a MempoolTransaction.
//
struct MempoolCallbackProcessor {
  // This will consume the callback on this transaction, and delete it from the mempool transaction.
  // This method is fully thread safe.
  void RunSubmissionCallback(AnyThread, MempoolTransaction& mempool_transaction,
                             MempoolResult<void> result) {
    RELEASE_ASSERT(mempool_transaction.submission_callback);
    submission_callback_queue.enqueue(
        QueuedSubmissionCallback{result, std::move(*mempool_transaction.submission_callback)});
    mempool_transaction.submission_callback.reset();
  }

  void RunSignMerkleRootRequestCallback(AnyThread, const MempoolTransaction& mempool_transaction,
                                        SignMerkleRootRequest request) {
    RELEASE_ASSERT(mempool_transaction.sign_merkle_root_request_callback);
    merkle_root_callback_queue.enqueue(QueuedSignMerkleRootCallback{
        std::move(request), *mempool_transaction.sign_merkle_root_request_callback});
  }

  void ProcessCallbacks(ProposerThread thread) {
    // Process the submission results.
    QueuedSubmissionCallback submission_result;
    while (submission_callback_queue.try_dequeue(submission_result)) {
      MempoolStatusCode status_code =
          submission_result.result ? MempoolStatusCode::SUCCESS : submission_result.result.error();
      kSubmissionResults.Get(status_code).Increment();
      submission_result.submission_callback(thread, submission_result.result);
    }

    // Process the sign merkle root requests.
    QueuedSignMerkleRootCallback merkle_request;
    while (merkle_root_callback_queue.try_dequeue(merkle_request)) {
      merkle_request.callback(thread, merkle_request.request);
    }
  }

private:
  struct QueuedSubmissionCallback {
    MempoolResult<void> result;
    MempoolSubmissionCallback submission_callback;
  };

  struct QueuedSignMerkleRootCallback {
    SignMerkleRootRequest request;
    SignMerkleRootRequestCallback callback;
  };

  moodycamel::ConcurrentQueue<QueuedSubmissionCallback> submission_callback_queue;
  moodycamel::ConcurrentQueue<QueuedSignMerkleRootCallback> merkle_root_callback_queue;
};

}  // namespace somnia::mempool