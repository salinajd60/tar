#pragma once

#include "collections.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/enum.h"
#include "somnia/lib/logging.h"
#include "somnia/lib/tagged_variant.h"
#include <spdlog/fmt/ostr.h>
#include <spdlog/spdlog.h>
#include <array>
#include <mutex>
#include <ratio>

namespace prometheus {
class Gauge;
class Histogram;
class TextSerializer;
}  // namespace prometheus

// We provide our own metric classes, which internally end up writing to prometheus. Our metrics
// wrappers end up with the same assembly as writing to a normal variable, for both gauges and
// counters.
namespace somnia {

using MetricLabels = std::map<std::string, std::string>;

namespace metrics::internal {
struct RegisteredValueMetric {
  RegisteredValueMetric(const std::string& name, MetricLabels labels,
                        std::function<void()> on_update);
  virtual ~RegisteredValueMetric();

  // Metrics are not movable, because we keep pointers to them in the metrics registry.
  NON_COPYABLE_OR_MOVABLE(RegisteredValueMetric);

  void UpdateMetric();
  double GetMetricsValue() const;
  void SetMetricValue(double value);

private:
  std::function<void()> on_update;
  prometheus::Gauge* prometheus_gauge;
  std::shared_ptr<bool> registry_is_alive;
};

struct RegisteredHistogramMetric {
  RegisteredHistogramMetric(const std::string& name, const MetricLabels& labels,
                            const std::vector<double>& buckets);

  void Observe(double sample);

private:
  prometheus::Histogram* prometheus_histogram;
};
}  // namespace metrics::internal

struct MetricsRegistry {
  MetricsRegistry();
  ~MetricsRegistry();
  std::string SerialiseMetrics();
  // This returns a shared pointer which will be set to false when the metrics registry is destroyed
  // (so that metrics can avoid calling `UnregisterValueMetric`).
  std::shared_ptr<bool> RegisterValueMetric(metrics::internal::RegisteredValueMetric& value_metric);
  void UnregisterValueMetric(metrics::internal::RegisteredValueMetric& value_metric);
  // This callback will be fired just before the metrics are collected. It will be fired on any
  // thread which calls SerialiseMetrics.
  void AddOnMetricsRequestListener(std::function<void()> listener);

private:
  std::shared_ptr<bool> registry_is_alive = std::make_shared<bool>(true);
  std::unique_ptr<prometheus::TextSerializer> serializer;
  std::mutex lock;
  std::set<metrics::internal::RegisteredValueMetric*> all_value_metrics;
  std::vector<std::function<void()>> on_metrics_request_listeners;
};

inline MetricsRegistry& GetGlobalMetricsRegistry() {
  static MetricsRegistry kMetricsRegistry;
  return kMetricsRegistry;
}

// This is a gauge metric (that can only be set). This is thread-safe, and is just as efficient as
// the thread-unsafe version (because we use relaxed atomics, so it is equivalent to no atomics on
// x86).
template <typename T>
struct GaugeMetric {
  GaugeMetric(const std::string& name, MetricLabels labels = {})
  : registered_value_metric(name, std::move(labels), [this] { UpdateMetric(); }) {
    // Initialise the gauge to the current value from the prometheus metric, in case a previous
    // metric with this exact set of labels has been used before.
    value.store(static_cast<double>(registered_value_metric.GetMetricsValue()),
                std::memory_order_relaxed);
  }

  void Set(T new_value) {
    // We set the value with a relaxed memory ordering, as we don't provide any consistency
    // guarantees with our metrics.
    value.store(new_value, std::memory_order_relaxed);
  }

  T Get() const {
    return value.load(std::memory_order_relaxed);
  }

private:
  std::atomic<T> value = 0;
  metrics::internal::RegisteredValueMetric registered_value_metric;

  void UpdateMetric() {
    registered_value_metric.SetMetricValue(
        static_cast<double>(value.load(std::memory_order_relaxed)));
  }
};

// This is a counter metric which is not thread safe. It can only be incremented from a single
// thread.
template <typename T>
struct ThreadUnsafeCounterMetric {
  ThreadUnsafeCounterMetric(const std::string& name, MetricLabels labels = {})
  : registered_value_metric(name, std::move(labels), [this] { UpdateMetric(); }) {
    // Initialise the counter to the current value from the prometheus metric, in case a previous
    // metric with this exact set of labels has been used before.
    counter = static_cast<double>(registered_value_metric.GetMetricsValue());
  }

  NON_COPYABLE_OR_MOVABLE(ThreadUnsafeCounterMetric);

  void Increment(T value = 1) {
    // We still require relaxed atomics because the metrics thread itself will read this value, but
    // there is no overhead compared to a non-atomic increment, on x86 at least.
    T current_value = counter.load(std::memory_order_relaxed);
    T new_value = current_value + value;
    counter.store(new_value, std::memory_order_relaxed);
  }

  T Get() const {
    return counter.load(std::memory_order_relaxed);
  }

  // This is used in tests, but is only safe if called entirely synchronously with any call to
  // Increment or Get.
  void SetUnsafe(T value) {
    counter = value;
  }

private:
  std::atomic<T> counter = 0;
  metrics::internal::RegisteredValueMetric registered_value_metric;

  void UpdateMetric() {
    registered_value_metric.SetMetricValue(
        static_cast<double>(counter.load(std::memory_order_relaxed)));
  }
};

// This is a counter metric which is thread safe. It uses atomic increments with a relaxed memory
// ordering.
template <typename T>
struct ThreadSafeCounterMetric {
  ThreadSafeCounterMetric(const std::string& name, MetricLabels labels = {})
  : registered_value_metric(name, std::move(labels), [this] { UpdateMetric(); }) {
    // Initialise the counter to the current value from the prometheus metric, in case a previous
    // metric with this exact set of labels has been used before.
    counter.store(static_cast<double>(registered_value_metric.GetMetricsValue()),
                  std::memory_order_relaxed);
  }

  NON_COPYABLE_OR_MOVABLE(ThreadSafeCounterMetric);

  void Increment(T value = 1) {
    // We set the value with a relaxed memory ordering, as we don't provide any consistency
    // guarantees with our metrics.
    counter.fetch_add(value, std::memory_order_relaxed);
  }

  T Get() const {
    return counter.load(std::memory_order_relaxed);
  }

private:
  std::atomic<T> counter = 0;
  metrics::internal::RegisteredValueMetric registered_value_metric;

  void UpdateMetric() {
    registered_value_metric.SetMetricValue(
        static_cast<double>(counter.load(std::memory_order_relaxed)));
  }
};

// Histogram metrics just forward the observation straight to the prometheus metric.
template <typename T>
struct HistogramMetric {
  HistogramMetric(const std::string& name, const MetricLabels& labels,
                  const std::vector<T>& buckets) {
    std::vector<double> double_buckets;
    double_buckets.reserve(buckets.size());
    for (T bucket : buckets) {
      double_buckets.emplace_back(bucket);
    }

    registered_histogram_metric.emplace(name, labels, double_buckets);
  }

  void Observe(T sample) {
    registered_histogram_metric->Observe(static_cast<double>(sample));
  }

private:
  std::optional<metrics::internal::RegisteredHistogramMetric> registered_histogram_metric;
};

template <typename EnumType, typename MetricType>
struct PerEnumMetric {
  PerEnumMetric(const std::string& metric_name) {
    for (std::size_t i = 0; i < metrics.size(); i++) {
      metrics[i] = std::make_unique<MetricType>(
          metric_name, MetricLabels{{"value", fmt::format("{}", static_cast<EnumType>(i))}});
    }
  }

  MetricType& Get(EnumType value) {
    DEBUG_ASSERT(static_cast<std::size_t>(value) < metrics.size());
    return *metrics[static_cast<std::size_t>(value)];
  }

private:
  std::array<std::unique_ptr<MetricType>, MaximumEnumValue<EnumType>() + 1> metrics;
};

template <typename TaggedVariantType, typename MetricType>
struct PerTaggedVariantMetric {
  PerTaggedVariantMetric(const std::string& metric_name) {
    for (std::size_t i = 0; i < std::variant_size_v<TaggedVariantType>; i++) {
      metrics[i] = std::make_unique<MetricType>(
          metric_name,
          MetricLabels{{"tag", fmt::format("{}", TaggedVariantType::GetTagOfVariantIndex(i))}});
    }
  }

  MetricType& Get(const TaggedVariantType& value) {
    return *metrics[value.index()];
  }

private:
  std::array<std::unique_ptr<MetricType>, std::variant_size_v<TaggedVariantType>> metrics;
};

template <typename Func>
inline MonotonicClock::duration Time(Func&& method) {
  auto start_time = MonotonicClock::now();
  method();
  auto end_time = MonotonicClock::now();
  return end_time - start_time;
}

template <typename Func>
inline double TimeMicros(Func&& method) {
  return static_cast<double>(
      std::chrono::duration_cast<std::chrono::microseconds>(Time(method)).count());
}

inline std::uint64_t GetCurrentTimeCycles() {
  // rdtsc increases at a fixed rate on modern CPUs (with `constant_tsc` CPU flag), regardless of
  // CPU scaling. This value is consistent across different cores of the same CPU chip only.
  //
  // This costs around 7ns.
  return __rdtsc();
}

template <typename Func>
inline std::uint64_t TimeCycles(Func&& method) {
  std::uint64_t start = GetCurrentTimeCycles();
  method();
  std::uint64_t end = GetCurrentTimeCycles();
  DEBUG_ASSERT(end >= start);
  return end - start;
}

struct TimedBlock {
  // We statically remember the last logged time for each metric.
  struct StaticMetricData {
    const char* name;
    ThreadSafeCounterMetric<double>& metric;
    MonotonicClock::duration expected_max_time;
    MonotonicClock::duration duration_to_beat;
    MonotonicClock::time_point next_reset_time;
  };

  TimedBlock(StaticMetricData& metric_data) : metric_data{metric_data} {
    // Start the timer.
    start_time = MonotonicClock::now();
  }

  ~TimedBlock() {
    // Stop the timer.
    auto end_time = MonotonicClock::now();
    auto elapsed_time = end_time - start_time;
    double elapsed_time_seconds = std::chrono::duration<double>(elapsed_time).count();

    // And add into the metric.
    metric_data.metric.Increment(elapsed_time_seconds);

    // We log the time if it is significantly higher than the last maximum in the past 20 seconds.
    if (elapsed_time > metric_data.expected_max_time) {
      // See if the static data needs to be reset.
      if (end_time >= metric_data.next_reset_time) {
        metric_data.duration_to_beat = metric_data.expected_max_time;
        metric_data.next_reset_time = end_time + std::chrono::seconds(20);
      }

      // Then see if this beats the static data.
      if (elapsed_time > metric_data.duration_to_beat) {
        spdlog::debug("TimedBlock {} had large elapsed time {} ms", metric_data.name,
                      static_cast<std::uint64_t>(elapsed_time_seconds * 1000));
        metric_data.duration_to_beat = (elapsed_time * 3) / 2;
      }
    }
  }

  NON_COPYABLE_OR_MOVABLE(TimedBlock)

private:
  StaticMetricData& metric_data;
  MonotonicClock::time_point start_time;
};

#define TIMED_BLOCK_WITH_EXPECTED_TIME(name, expected_time)                            \
  static ThreadSafeCounterMetric<double> name##_metric{"timed_block",                  \
                                                       MetricLabels{{"name", #name}}}; \
  static thread_local TimedBlock::StaticMetricData name##_metric_data{                 \
      #name, name##_metric, expected_time, expected_time, MonotonicClock::now()};      \
  TimedBlock name##_timed_block{name##_metric_data};

#define TIMED_BLOCK(name) TIMED_BLOCK_WITH_EXPECTED_TIME(name, std::chrono::milliseconds(50))

}  // namespace somnia