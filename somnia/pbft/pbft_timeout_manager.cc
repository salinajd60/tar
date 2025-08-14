#include "somnia/pbft/pbft_timeout_manager.h"
#include "somnia/lib/metrics.h"

namespace somnia::pbft {

inline GaugeMetric<double> kPbftTimeoutFactor{"pbft_timeout_factor"};

PbftTimeoutManager::PbftTimeoutManager(const PbftParameters& parameters)

: pbft_parameters{parameters} {
  RELEASE_ASSERT(parameters.local_parameters.timeout_factor_additive_decrease > 0);
  RELEASE_ASSERT(parameters.local_parameters.timeout_factor_multiplicative_increase > 1.0);
}

RealClock::duration PbftTimeoutManager::CurrentReceivedRequestTimeout() const {
  return std::chrono::duration_cast<RealClock::duration>(
      std::chrono::duration<double>{
          pbft_parameters.local_parameters.received_request_timeout_minimum} *
      timeout_factor);
}

RealClock::duration PbftTimeoutManager::CurrentNewSequenceNumberTimeout() const {
  return std::chrono::duration_cast<RealClock::duration>(
      std::chrono::duration<double>{
          pbft_parameters.local_parameters.new_sequence_number_timeout_minimum} *
      timeout_factor);
}

void PbftTimeoutManager::OnViewChanged() {
  // We increase the timeouts, to avoid view change churn.
  timeout_factor = std::min(
      timeout_factor * pbft_parameters.local_parameters.timeout_factor_multiplicative_increase,
      pbft_parameters.local_parameters.maximum_timeout_factor);
  UpdateMetrics();
}

void PbftTimeoutManager::OnNetworkFinished() {
  // Disable metrics when network finished, to avoid metrics from this timeout manager clobbering
  // metrics from timeout manages in later networks.
  metrics_enabled = false;
}

void PbftTimeoutManager::OnNewSequenceNumberCommitted() {
  // We decrease the timeouts, as this is 'non-faulty' behaviour.
  timeout_factor = std::max(
      1.0, timeout_factor - pbft_parameters.local_parameters.timeout_factor_additive_decrease);
  UpdateMetrics();
}

void PbftTimeoutManager::UpdateMetrics() {
  if (metrics_enabled) {
    kPbftTimeoutFactor.Set(timeout_factor);
  }
}

}  // namespace somnia::pbft
