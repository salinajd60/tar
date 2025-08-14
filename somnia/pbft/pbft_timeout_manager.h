#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_parameters.h"

namespace somnia::pbft {

// This struct decides the duration for the following view timeouts:
// - Request timeout (request received -> request executed).
// - Next sequence number timeout (sequence number n -> sequence number n+1).
//
// This timeout is dynamic, currently both timeouts change like so:
// - Increase whenever a view is timed out.
// - Decrease whenever a sequence number is committed.
//
// This timeout is introduced to avoid 'new view churn', where many non-faulty leaders have their
// views timed out in a row, perhaps due to network conditions or a bug. When this happens timeout
// will increase quickly to avoid many view changes in quick succession. Once normal operations are
// resumed, this is signalled by sequence numbers being committed, which decreases the timeout back
// to it's minimum.
//
// This is implemented with a 'multiplicative-increase' / 'additive-decrease' strategy, where we
// increase/decrease a 'timeout factor', which we multiply the minimum timeout by (the minimum
// timeouts as specified in `PbftParameters`). The timeout factor is bounded between 1.0 and the
// 'maximum_timeout_factor' as configured in `PbftParameters`.
struct PbftTimeoutManager {
  PbftTimeoutManager(const PbftParameters& parameters);

  // Timeout getters
  RealClock::duration CurrentReceivedRequestTimeout() const;
  RealClock::duration CurrentNewSequenceNumberTimeout() const;

  // Signals that influence timeouts
  void OnNewSequenceNumberCommitted();
  void OnViewChanged();

  void OnNetworkFinished();

private:
  PbftParameters pbft_parameters;
  bool metrics_enabled = true;
  double timeout_factor = 1.0;

  void UpdateMetrics();
};

}  // namespace somnia::pbft
