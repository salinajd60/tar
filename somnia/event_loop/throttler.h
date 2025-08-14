#pragma once
#include "somnia/event_loop/event_loop.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/collections.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/smash/smash.h"

namespace somnia {

// An erased throttler that can hold any type of throttler.
// This is used to allow different types of throttlers to be registered in the ThrottlerRegistry.
struct AnyThrottler final {
  AnyThrottler() = default;
  template <typename T, std::enable_if_t<std::is_pointer_v<T>, std::int32_t> = 0>
  AnyThrottler(T throttler) : throttler_impl{std::make_shared<ThrottlerImpl<T>>(throttler)} {
    DEBUG_ASSERT(throttler);
  }
  AnyThrottler(const AnyThrottler&) = default;
  AnyThrottler(AnyThrottler&&) = default;

  AnyThrottler& operator=(const AnyThrottler&) = default;
  AnyThrottler& operator=(AnyThrottler&&) = default;

  std::size_t ID() const {
    if (!throttler_impl) {
      return {};
    }
    return throttler_impl->ID();
  }

  const std::string& Name() const {
    if (!throttler_impl) {
      static const std::string empty_name;
      return empty_name;
    }
    return throttler_impl->GetName();
  }

  std::size_t Size() const {
    if (!throttler_impl) {
      return 0;
    }
    return throttler_impl->Size();
  }

  void Tick() {
    if (!throttler_impl) {
      return;
    }
    throttler_impl->Tick();
  }

  const ThreadUnsafeCounterMetric<std::uint64_t>& GetMetric() const {
    DEBUG_ASSERT(throttler_impl);
    return throttler_impl->GetMetric();
  }

private:
  struct IThrottler {
    virtual ~IThrottler() = default;
    virtual std::size_t ID() const = 0;
    virtual const std::string& GetName() const = 0;
    virtual std::size_t Size() const = 0;
    virtual void Tick() = 0;
    virtual const ThreadUnsafeCounterMetric<std::uint64_t>& GetMetric() const = 0;
  };

  template <typename T>
  struct ThrottlerImpl : IThrottler {
    T throttler = nullptr;

    ThrottlerImpl(T throttler) : throttler{throttler} {
      DEBUG_ASSERT(throttler);
    }

    virtual ~ThrottlerImpl() = default;
    virtual std::size_t ID() const override {
      return throttler->ID();
    }
    virtual const std::string& GetName() const override {
      return throttler->GetName();
    }
    virtual std::size_t Size() const override {
      return throttler->Size();
    }
    virtual void Tick() override {
      throttler->Tick();
    }
    const ThreadUnsafeCounterMetric<std::uint64_t>& GetMetric() const override {
      return throttler->GetMetric();
    }
  };

  std::shared_ptr<IThrottler> throttler_impl;
};

// ThrottlerRegistry is a singleton that manages all throttlers.
// Its main purpose is to periodically call Tick on all registered throttlers.
struct ThrottlerRegistry final {
  static ThrottlerRegistry& Instance() {
    static ThrottlerRegistry instance;
    return instance;
  }

  void Register(AnyThrottler throttler);
  void Unregister(std::size_t id);
  void StartTick();
  void Tick();
  void StopTick();
  FastLock& GetMutex();
  const somnia::UnorderedMap<std::size_t, AnyThrottler>& GetThrottlers() const;

  template <typename Functor>
  void ForEachThrottler(Functor&& functor) {
    std::lock_guard<FastLock> lock{m};
    for (auto& [id, throttler] : throttlers) {
      functor(throttler);
    }
  }

  ~ThrottlerRegistry();

protected:
  ThrottlerRegistry();

private:
  FastLock m;
  somnia::UnorderedMap<std::size_t, AnyThrottler> throttlers;
  IsRunningFlag running = true;
  somnia::BackgroundInterval background_interval;
};

struct BasePerPeriodPolicy {
  std::size_t Size() const;
  void Tick();

protected:
  BasePerPeriodPolicy() = default;
  BasePerPeriodPolicy(std::size_t max_size);
  BasePerPeriodPolicy(std::size_t max_size, std::chrono::milliseconds period);

  template <typename Predicate>
  bool ShouldDrop(const Hash& raw_ip, Predicate predicate) {
    std::lock_guard<FastLock> lock{m};
    auto it = per_ip.find(raw_ip);
    if (it == per_ip.end()) {
      per_ip.emplace(raw_ip, 0);
      it = per_ip.find(raw_ip);
    }
    return predicate(it->second, max_size);
  }

private:
  std::size_t max_size = 100;
  std::chrono::milliseconds period = std::chrono::seconds(1);
  MonotonicClock::time_point last_reset = MonotonicClock::now();
  mutable FastLock m;
  somnia::UnorderedMap<Hash, std::size_t> per_ip;
};

// This policy limits the number of requests per message per IP per time period.
struct NumberOfRequestsPerPeriodPolicy final : public BasePerPeriodPolicy {
  NumberOfRequestsPerPeriodPolicy() = default;
  NumberOfRequestsPerPeriodPolicy(std::size_t max_requests);
  NumberOfRequestsPerPeriodPolicy(std::size_t max_requests, std::chrono::milliseconds period);

  bool ShouldDrop(const Hash& raw_ip);
};

// This policy limits the number of bytes per IP per time period.
struct NumberOfBytesPerPeriodPolicy final : public BasePerPeriodPolicy {
  NumberOfBytesPerPeriodPolicy() = default;
  NumberOfBytesPerPeriodPolicy(std::size_t max_bytes);
  NumberOfBytesPerPeriodPolicy(std::size_t max_bytes, std::chrono::milliseconds period);

  bool ShouldDrop(const Hash& raw_ip, std::size_t bytes);
};

using DefaultThrottlerPolicy = NumberOfRequestsPerPeriodPolicy;

// A throttler is a type that can used to limit the rate of certain requests.
// This is an attempt at a DDoS protection mechanism, where we can limit the rate of certain
// types of requests so that a receiver isn't processing the same request over and over again.
// The Policy type can be used to implement more complex throttling
// policies, such as rate limiting based on less strict equality or anything that is needed for the
// specific use case.
template <typename Policy>
struct Throttler final {
  template <typename... PolicyArgs>
  Throttler(const std::string& throttler_name, PolicyArgs&&... args)
  : policy{std::forward<PolicyArgs>(args)...}
  , throttler_metric{std::make_unique<ThreadUnsafeCounterMetric<std::uint64_t>>(
        "throttler_num_dropped", MetricLabels{{"throttler", throttler_name}})}
  , name{std::move(throttler_name)} {
    ThrottlerRegistry::Instance().Register(AnyThrottler{this});
  }

  ~Throttler() {
    ThrottlerRegistry::Instance().Unregister(ID());
  }

  // We need an identifier to add this to the ThrottlerRegistry. The address of the throttler
  // gives us a unique identifier.
  std::size_t ID() const {
    return reinterpret_cast<std::size_t>(this);
  }

  // Returns the name of the throttler. This is useful for debugging and monitoring purposes.
  const std::string& GetName() const {
    return name;
  }

  // Returns the number of items currently being throttled.
  // This is useful for debugging and monitoring purposes.
  std::size_t Size() const {
    return policy.Size();
  }

  // This method will return true if the message handler should ignore the request,
  // otherwise it will return false and the request should be processed.
  template <typename... Args>
  bool ShouldDrop(const Args&... args) {
    auto should_drop = policy.ShouldDrop(std::forward<const Args&>(args)...);
    if (should_drop) {
      throttler_metric->Increment();
    }
    return should_drop;
  }

  // This method is called periodically to clean up expired items based on the TTL.
  void Tick() {
    policy.Tick();
  }

  // Returns the metric that tracks the number of throttled requests.
  // This is useful for monitoring and debugging purposes.
  const ThreadUnsafeCounterMetric<std::uint64_t>& GetMetric() const {
    return *throttler_metric;
  }

  Policy policy;
  std::unique_ptr<ThreadUnsafeCounterMetric<std::uint64_t>> throttler_metric;
  std::string name;
};

}  // namespace somnia