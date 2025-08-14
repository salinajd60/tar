#include "../lib/checkpointed_map.h"
#include <gtest/gtest.h>

using namespace somnia;

TEST(CheckpointedMapTest, AddAndGet) {
  CheckpointedMap<int, int> map;

  map.Set(0, 10);
  map.Set(1, 20);
  map.Set(2, 40);
  map.Remove(1);

  ASSERT_EQ(map.Get(0), Optional(10));
  ASSERT_EQ(map.Get(1), std::nullopt);
  ASSERT_EQ(map.Get(2), Optional(40));
  ASSERT_EQ(map.Get(3), std::nullopt);
}

TEST(CheckpointedMapTest, Checkpoints) {
  CheckpointedMap<int, int> map;

  map.Set(0, 10);
  map.Set(1, 20);

  CheckpointedMapCheckpoint checkpoint = map.CreateCheckpoint();

  map.Set(2, 40);
  map.Remove(1);

  ASSERT_EQ(map.Get(0), Optional(10));
  ASSERT_EQ(map.Get(1), std::nullopt);
  ASSERT_EQ(map.Get(2), Optional(40));
  ASSERT_EQ(map.Get(3), std::nullopt);

  map.RevertToCheckpoint(checkpoint);

  ASSERT_EQ(map.Get(0), Optional(10));
  ASSERT_EQ(map.Get(1), Optional(20));
  ASSERT_EQ(map.Get(2), std::nullopt);
  ASSERT_EQ(map.Get(3), std::nullopt);
}