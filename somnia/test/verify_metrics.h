#pragma once

#include "prometheus/registry.h"
#include "somnia/lib/metrics.h"

namespace somnia {
extern prometheus::Registry& GetPrometheusRegistry();
}

namespace somnia {

inline void VerifyMetrics(std::function<bool(const prometheus::MetricFamily&)> family_predicate,
                          std::function<bool(const prometheus::ClientMetric&)> metric_predicate,
                          std::function<void(const prometheus::ClientMetric&)> assertion_functor) {
  // Verify metric usage
  GetGlobalMetricsRegistry().SerialiseMetrics();
  auto metric_families = GetPrometheusRegistry().Collect();
  for (const auto& family : metric_families) {
    if (!family_predicate(family)) {
      continue;
    }

    for (const auto& mtc : family.metric) {
      if (!metric_predicate(mtc)) {
        continue;
      }
      // This is our metric of interest
      assertion_functor(mtc);
      break;
    }
  }
}

}  // namespace somnia