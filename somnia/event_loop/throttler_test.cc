#include "somnia/event_loop/throttler.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

template <typename T, typename U>
void RunSingleThreadedThrottlerTest(Throttler<T>& throttler, const std::vector<U>& items) {
  ThrottlerRegistry::Instance().StopTick();

  ASSERT_EQ(throttler.Size(), 0);
  ASSERT_EQ(throttler.ID(), reinterpret_cast<std::size_t>(&throttler));

  for (const auto& item : items) {
    ASSERT_FALSE(throttler.ShouldDrop(item));
  }

  // Drop the same items again, which should be throttled.
  for (const auto& item : items) {
    ASSERT_TRUE(throttler.ShouldDrop(item));
  }

  ThrottlerRegistry::Instance().Tick();

  // The TTL should have expired, so the throttler should not throttle the items anymore.
  auto& registry = ThrottlerRegistry::Instance();
  ASSERT_EQ(registry.GetThrottlers().begin()->second.Size(), 0);

  for (const auto& item : items) {
    ASSERT_FALSE(throttler.ShouldDrop(item));
  }

  // Check that the throttler is in the ThrottlerRegistry.
  ASSERT_EQ(registry.GetThrottlers().size(), 1);
  ASSERT_EQ(registry.GetThrottlers().begin()->first, throttler.ID());
  ASSERT_EQ(registry.GetThrottlers().begin()->second.Size(), items.size());
  ASSERT_EQ(registry.GetThrottlers().begin()->second.ID(), throttler.ID());
}

TEST(ThrottlerTest, SingleThreadNumberOfRequestsPerPeriodPolicy) {
  Throttler<NumberOfRequestsPerPeriodPolicy> throttler{"foobar", static_cast<std::size_t>(1),
                                                       std::chrono::milliseconds(0)};
  std::vector<Hash> items{Hash{0}, Hash{1}, Hash{2}, Hash{3}, Hash{4},
                          Hash{5}, Hash{6}, Hash{7}, Hash{8}, Hash{9}};
  RunSingleThreadedThrottlerTest(throttler, items);
}

template <typename T, typename U>
void RunMultiThreadedThrottlerTest(Throttler<T>& throttler, const std::vector<U>& items) {
  ThrottlerRegistry::Instance().StopTick();

  std::atomic_bool done{false};
  std::vector<std::thread> threads;
  std::size_t num_threads = items.size();
  for (std::size_t i = 0; i < num_threads; ++i) {
    threads.emplace_back(
        [&](std::size_t index) {
          while (!done) {
            throttler.ShouldDrop(items[index]);
          }
        },
        i);
  }

  auto& registry = ThrottlerRegistry::Instance();
  for (std::size_t i = 0; i < 3; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::lock_guard<FastLock> lock{registry.GetMutex()};
    ASSERT_EQ(registry.GetThrottlers().begin()->second.Size(), num_threads);
  }

  done = true;
  for (auto& thread : threads) {
    thread.join();
  }

  ThrottlerRegistry::Instance().Tick();

  // Check that the throttler is still in the ThrottlerRegistry.
  std::lock_guard<FastLock> lock{registry.GetMutex()};
  ASSERT_EQ(registry.GetThrottlers().size(), 1);
  ASSERT_EQ(registry.GetThrottlers().begin()->first, throttler.ID());
  ASSERT_EQ(registry.GetThrottlers().begin()->second.Size(), 0);
  ASSERT_EQ(registry.GetThrottlers().begin()->second.ID(), throttler.ID());
}

TEST(ThrottlerTest, MultiThreadNumberOfRequestsPerPeriodPolicy) {
  Throttler<NumberOfRequestsPerPeriodPolicy> throttler{"foobar", static_cast<std::size_t>(1),
                                                       std::chrono::milliseconds(0)};
  std::vector<Hash> items{Hash{0}, Hash{1}, Hash{2}, Hash{3}, Hash{4},
                          Hash{5}, Hash{6}, Hash{7}, Hash{8}, Hash{9}};
  RunMultiThreadedThrottlerTest(throttler, items);
}

TEST(ThrottlerTest, MultipleThrottlers) {
  Throttler<NumberOfRequestsPerPeriodPolicy> throttler1{"foobar", static_cast<std::size_t>(1),
                                                        std::chrono::milliseconds(500)};
  Throttler<NumberOfRequestsPerPeriodPolicy> throttler2{"foobar", static_cast<std::size_t>(1),
                                                        std::chrono::milliseconds(500)};

  auto& registry = ThrottlerRegistry::Instance();
  ASSERT_EQ(registry.GetThrottlers().size(), 2);
  ASSERT_EQ(registry.GetThrottlers().at(throttler1.ID()).Size(), 0);
  ASSERT_EQ(registry.GetThrottlers().at(throttler2.ID()).Size(), 0);
  ASSERT_FALSE(throttler1.ShouldDrop(Hash{0}));
  ASSERT_FALSE(throttler2.ShouldDrop(Hash{1}));
  ASSERT_TRUE(throttler1.ShouldDrop(Hash{0}));
  ASSERT_TRUE(throttler2.ShouldDrop(Hash{1}));
}

TEST(ThrottlerTest, NumberOfBytesPerPeriodPolicyTest) {
  NumberOfBytesPerPeriodPolicy policy{1 * 1024, std::chrono::milliseconds(0)};
  ASSERT_FALSE(policy.ShouldDrop(Hash{0}, 512));  // Should not drop
  ASSERT_FALSE(policy.ShouldDrop(Hash{0}, 512));
  ASSERT_TRUE(policy.ShouldDrop(Hash{0}, 1));     // Should drop, total is now 1025 bytes
  ASSERT_TRUE(policy.ShouldDrop(Hash{0}, 512));   // Should still drop, total is 1537 bytes
  ASSERT_FALSE(policy.ShouldDrop(Hash{1}, 512));  // Should not drop
  ASSERT_FALSE(policy.ShouldDrop(Hash{1}, 512));
  ASSERT_TRUE(policy.ShouldDrop(Hash{1}, 1));     // Should drop, total is now 1025 bytes
  ASSERT_TRUE(policy.ShouldDrop(Hash{1}, 512));   // Should still drop, total is 1537 bytes
  policy.Tick();                                  // Reset the policy
  ASSERT_FALSE(policy.ShouldDrop(Hash{0}, 512));  // Should not drop, total is now 512 bytes
  ASSERT_FALSE(policy.ShouldDrop(Hash{1}, 512));  // Should not drop, total is now 512 bytes
}
