#include "somnia/event_loop/throttler.h"

using namespace somnia;

ThrottlerRegistry::~ThrottlerRegistry() {
  std::lock_guard<FastLock> lock{m};
  StopTick();
}

ThrottlerRegistry::ThrottlerRegistry()
: background_interval{"throttler", std::chrono::milliseconds(100), [&]() {
                        if (!running) {
                          return;
                        }
                        Tick();
                      }} {}

void ThrottlerRegistry::Register(AnyThrottler throttler) {
  std::lock_guard<FastLock> lock{m};
  throttlers[throttler.ID()] = std::move(throttler);
}

void ThrottlerRegistry::Unregister(std::size_t id) {
  std::lock_guard<FastLock> lock{m};
  throttlers.erase(id);
}

void ThrottlerRegistry::StartTick() {
  running = true;
}

void ThrottlerRegistry::Tick() {
  std::lock_guard<FastLock> lock{m};
  for (auto& [id, throttler] : throttlers) {
    throttler.Tick();
  }
}

void ThrottlerRegistry::StopTick() {
  running = false;
}

FastLock& ThrottlerRegistry::GetMutex() {
  return m;
}

const somnia::UnorderedMap<std::size_t, AnyThrottler>& ThrottlerRegistry::GetThrottlers() const {
  return throttlers;
}

BasePerPeriodPolicy::BasePerPeriodPolicy(std::size_t max_size) : max_size{max_size} {}
BasePerPeriodPolicy::BasePerPeriodPolicy(std::size_t max_size, std::chrono::milliseconds period)
: max_size{max_size}, period{period} {}

std::size_t BasePerPeriodPolicy::Size() const {
  std::lock_guard<FastLock> lock{m};
  return per_ip.size();
}

void BasePerPeriodPolicy::Tick() {
  std::lock_guard<FastLock> lock{m};
  auto now = MonotonicClock::now();
  // Reset the request counts if the period has passed.
  if (now - last_reset >= period) {
    per_ip.clear();
    last_reset = now;
  }
}

NumberOfRequestsPerPeriodPolicy::NumberOfRequestsPerPeriodPolicy(std::size_t max_requests)
: BasePerPeriodPolicy{max_requests} {}
NumberOfRequestsPerPeriodPolicy::NumberOfRequestsPerPeriodPolicy(std::size_t max_requests,
                                                                 std::chrono::milliseconds period)
: BasePerPeriodPolicy{max_requests, period} {}

bool NumberOfRequestsPerPeriodPolicy::ShouldDrop(const Hash& raw_ip) {
  return BasePerPeriodPolicy::ShouldDrop(raw_ip, [](std::size_t& count, std::size_t max_requests) {
    if (count < max_requests) {
      ++count;
      return false;
    }
    return true;
  });
}

NumberOfBytesPerPeriodPolicy::NumberOfBytesPerPeriodPolicy(std::size_t max_bytes)
: BasePerPeriodPolicy{max_bytes, std::chrono::seconds(30)} {}
NumberOfBytesPerPeriodPolicy::NumberOfBytesPerPeriodPolicy(std::size_t max_bytes,
                                                           std::chrono::milliseconds period)
: BasePerPeriodPolicy{max_bytes, period} {}

bool NumberOfBytesPerPeriodPolicy::ShouldDrop(const Hash& raw_ip, std::size_t bytes) {
  return BasePerPeriodPolicy::ShouldDrop(
      raw_ip, [bytes](std::size_t& current_bytes, std::size_t max_bytes) {
        if (current_bytes < max_bytes) {
          current_bytes += bytes;
          return false;
        }
        return true;
      });
}
