#include "somnia/lib/metrics.h"
#include <prometheus/counter.h>
#include <prometheus/gauge.h>
#include <prometheus/histogram.h>
#include <prometheus/registry.h>
#include <prometheus/text_serializer.h>

namespace somnia {

prometheus::Registry& GetPrometheusRegistry() {
  static prometheus::Registry kPrometheusRegistry{prometheus::Registry::InsertBehavior::Merge};
  return kPrometheusRegistry;
}

namespace metrics::internal {

RegisteredValueMetric::RegisteredValueMetric(const std::string& name, MetricLabels labels,
                                             std::function<void()> on_update)
: on_update{std::move(on_update)} {
  // Add the prometheus metric as a gauge.
  prometheus_gauge =
      &prometheus::BuildGauge().Name(name).Register(GetPrometheusRegistry()).Add(std::move(labels));

  // And register this metric with the metrics registry.
  registry_is_alive = GetGlobalMetricsRegistry().RegisterValueMetric(*this);
}

RegisteredValueMetric::~RegisteredValueMetric() {
  if (!*registry_is_alive) {
    // The registry has been destroyed, so no need to unregister.
    return;
  }

  // Unregister this metric with the metrics registry.
  GetGlobalMetricsRegistry().UnregisterValueMetric(*this);
}

void RegisteredValueMetric::UpdateMetric() {
  on_update();
}

double RegisteredValueMetric::GetMetricsValue() const {
  return prometheus_gauge->Value();
}

void RegisteredValueMetric::SetMetricValue(double value) {
  // Set the prometheus metric.
  prometheus_gauge->Set(value);
}

RegisteredHistogramMetric::RegisteredHistogramMetric(const std::string& name,
                                                     const MetricLabels& labels,
                                                     const std::vector<double>& buckets) {
  // Just register as a prometheus metric.
  prometheus_histogram = &prometheus::BuildHistogram()
                              .Name(name)
                              .Register(GetPrometheusRegistry())
                              .Add(labels, buckets);
}

void RegisteredHistogramMetric::Observe(double sample) {
  prometheus_histogram->Observe(sample);
}

}  // namespace metrics::internal

MetricsRegistry::MetricsRegistry() {
  serializer = std::make_unique<prometheus::TextSerializer>();
}

MetricsRegistry::~MetricsRegistry() {
  // Mark that the registry is now destroyed.
  *registry_is_alive = false;
}

std::string MetricsRegistry::SerialiseMetrics() {
  std::lock_guard guard{lock};

  // Fire the listeners.
  for (auto& listener : on_metrics_request_listeners) {
    listener();
  }

  // Update each of the registered metrics.
  for (auto* metric : all_value_metrics) {
    metric->UpdateMetric();
  }

  // And collect the metrics.
  return serializer->Serialize(GetPrometheusRegistry().Collect());
}

std::shared_ptr<bool>
MetricsRegistry::RegisterValueMetric(metrics::internal::RegisteredValueMetric& value_metric) {
  std::lock_guard guard{lock};
  RELEASE_ASSERT(!all_value_metrics.count(&value_metric));
  all_value_metrics.emplace(&value_metric);
  return registry_is_alive;
}

void MetricsRegistry::UnregisterValueMetric(
    metrics::internal::RegisteredValueMetric& value_metric) {
  std::lock_guard guard{lock};
  RELEASE_ASSERT(all_value_metrics.count(&value_metric));
  all_value_metrics.erase(&value_metric);
}

void MetricsRegistry::AddOnMetricsRequestListener(std::function<void()> listener) {
  std::lock_guard guard{lock};
  on_metrics_request_listeners.emplace_back(std::move(listener));
}

}  // namespace somnia