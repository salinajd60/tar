#pragma once

#include "somnia/ice/immutable_block.h"
#include "somnia/ice/lru_cache.h"
#include "somnia/ice/parameters.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"

namespace somnia::ice::internal {

struct IceBackgroundWorker {
  IceBackgroundWorker(const IceParameters& parameters);
  ~IceBackgroundWorker();

  template <typename ResultType, typename InBackground, typename OnResult>
  void StartBackgroundTask(UnixTimestampMillis end_timestamp, InBackground&& in_background,
                           OnResult&& on_result) {
    // Create an instance of the result type on the heap to be used.
    std::shared_ptr<ResultType> result_ptr = std::make_shared<ResultType>();

    // Create a request object.
    Request request;
    request.end_timestamp = end_timestamp;

    request.background_thread = std::thread([result_ptr, in_background]() {
      // Run the background task to get the result.
      ResultType result = in_background();

      // Store the result on the heap.
      *result_ptr = std::move(result);
    });
    SetThreadName(request.background_thread, "ice_bg_worker");

    // By the time this is called the background thread must have completed, and the result is
    // therefore set on the heap.
    request.on_result = [result_ptr, on_result]() {
      // Call the result callback with the moved result from the heap.
      on_result(std::move(*result_ptr));
    };

    // Add into the requests vector, sorted by end timestamp.
    requests.insert(std::upper_bound(requests.begin(), requests.end(), request,
                                     [](const auto& a, const auto& b) {
                                       return a.end_timestamp < b.end_timestamp;
                                     }),
                    std::move(request));
  }

  void ProcessResults(UnixTimestampMillis current_time);
  void BlockingFlushAllRequests();

private:
  struct Request {
    UnixTimestampMillis end_timestamp;
    std::thread background_thread;
    std::function<void()> on_result;
  };
  IceParameters parameters;
  std::vector<Request> requests;
};

}  // namespace somnia::ice::internal