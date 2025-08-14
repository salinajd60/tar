#include "somnia/ice/ice_background_worker.h"

namespace somnia::ice::internal {

IceBackgroundWorker::IceBackgroundWorker(const IceParameters& parameters)
: parameters{parameters} {}

IceBackgroundWorker::~IceBackgroundWorker() {
  // Join the threads of any remaining requests.
  for (auto& request : requests) {
    request.background_thread.join();
  }
}

void IceBackgroundWorker::ProcessResults(UnixTimestampMillis current_time) {
  auto start_time = MonotonicClock::now();
  while (!requests.empty()) {
    Request& request = requests.front();
    if (current_time >= request.end_timestamp) {
      // Process this request. Wait for the background thread.
      request.background_thread.join();

      // And then call the result callback.
      request.on_result();

      requests.erase(requests.begin());
    } else {
      // This request has not expired yet.
      break;
    }
  }

  auto end_time = MonotonicClock::now();
  if (DurationToUnixMillis(end_time - start_time) > 10) {
    spdlog::info("IceBackgroundWorker::ProcessResults blocked for {} ms on {}.",
                 DurationToUnixMillis(end_time - start_time), parameters.local_parameters.name);
  }
}

void IceBackgroundWorker::BlockingFlushAllRequests() {
  auto start_time = MonotonicClock::now();
  while (!requests.empty()) {
    Request& request = requests.front();

    // Process this request. Wait for the background thread.
    request.background_thread.join();

    // And then call the result callback.
    request.on_result();

    requests.erase(requests.begin());
  }

  auto end_time = MonotonicClock::now();
  if (DurationToUnixMillis(end_time - start_time) > 10) {
    spdlog::info("IceBackgroundWorker::BlockingFlushAllRequests blocked for {} ms on {}.",
                 DurationToUnixMillis(end_time - start_time), parameters.local_parameters.name);
  }
}

}  // namespace somnia::ice::internal