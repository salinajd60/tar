#include "somnia/lib/ring_buffer.h"
#include <gtest/gtest.h>

namespace somnia {

template <typename T>
struct RingBufferTest : public ::testing::Test {
  static constexpr std::size_t kTestCapacity = 5;
  RingBuffer<T> buffer{kTestCapacity};
};

using TestTypes =
    ::testing::Types<std::uint8_t, std::uint16_t, std::uint32_t, std::uint64_t, std::int8_t,
                     std::int16_t, std::int32_t, std::int64_t, float, double>;
TYPED_TEST_SUITE(RingBufferTest, TestTypes);

TEST(RingBuffer, DefaultConstructor) {
  RingBuffer<int> buffer;
  EXPECT_TRUE(buffer.Empty());
  EXPECT_EQ(buffer.Size(), 0);
}

TEST(RingBuffer, CustomCapacityConstructor) {
  constexpr std::size_t capacity = 10;
  RingBuffer<int> buffer{capacity};
  EXPECT_TRUE(buffer.Empty());
  EXPECT_EQ(buffer.Size(), 0);
}

TEST(RingBuffer, CopyConstructor) {
  RingBuffer<int> buffer{3};
  buffer.Push(1);
  buffer.Push(2);

  RingBuffer<int> copy{buffer};
  EXPECT_EQ(copy.Size(), 2);
  EXPECT_EQ(copy.PeekFront(), 2);
  EXPECT_EQ(copy.PeekBack(), 1);
}

TEST(RingBuffer, MoveConstructor) {
  RingBuffer<int> buffer{3};
  buffer.Push(1);
  buffer.Push(2);

  RingBuffer<int> moved{std::move(buffer)};
  EXPECT_EQ(moved.Size(), 2);
  EXPECT_EQ(moved.PeekFront(), 2);
  EXPECT_EQ(moved.PeekBack(), 1);
}

TYPED_TEST(RingBufferTest, PushAndPop) {
  this->buffer.Push(10);
  EXPECT_FALSE(this->buffer.Empty());
  EXPECT_EQ(this->buffer.PeekFront(), 10);

  this->buffer.Pop();
  EXPECT_TRUE(this->buffer.Empty());
}

TYPED_TEST(RingBufferTest, MultiplePushPop) {
  this->buffer.Push(1);
  this->buffer.Push(2);
  this->buffer.Push(3);

  EXPECT_EQ(this->buffer.PeekFront(), 3);
  EXPECT_EQ(this->buffer.PeekBack(), 1);
  EXPECT_EQ(this->buffer.Size(), 3);

  this->buffer.Pop();
  EXPECT_EQ(this->buffer.PeekBack(), 2);
  EXPECT_EQ(this->buffer.Size(), 2);
}

TYPED_TEST(RingBufferTest, BufferFull) {
  for (std::size_t i = 0; i < this->buffer.Capacity(); ++i) {
    this->buffer.Push(static_cast<TypeParam>(i));
  }

  EXPECT_TRUE(this->buffer.Full());

  this->buffer.Push(static_cast<TypeParam>(99));
  EXPECT_TRUE(this->buffer.Full());
  ASSERT_TRUE(this->buffer.PeekFront() == this->buffer.Capacity() - 1);
}

TYPED_TEST(RingBufferTest, BufferEmpty) {
  EXPECT_TRUE(this->buffer.Empty());

  this->buffer.Push(42);
  EXPECT_FALSE(this->buffer.Empty());

  this->buffer.Pop();
  EXPECT_TRUE(this->buffer.Empty());
}

TYPED_TEST(RingBufferTest, WrapAround) {
  for (int i = 0; i < this->buffer.Capacity(); ++i) {
    this->buffer.Push(i);
  }

  this->buffer.Pop();
  this->buffer.Push(99);

  EXPECT_EQ(this->buffer.PeekFront(), 99);
}

TYPED_TEST(RingBufferTest, SizeFunction) {
  EXPECT_EQ(this->buffer.Size(), 0);

  this->buffer.Push(1);
  EXPECT_EQ(this->buffer.Size(), 1);

  this->buffer.Push(2);
  EXPECT_EQ(this->buffer.Size(), 2);

  this->buffer.Pop();
  EXPECT_EQ(this->buffer.Size(), 1);
}

TYPED_TEST(RingBufferTest, PeekFunctions) {
  this->buffer.Push(10);
  this->buffer.Push(20);

  EXPECT_EQ(this->buffer.PeekFront(), 20);
  EXPECT_EQ(this->buffer.PeekBack(), 10);
}

TYPED_TEST(RingBufferTest, PopEmptyBuffer) {
  EXPECT_TRUE(this->buffer.Empty());

  this->buffer.Pop();
  EXPECT_TRUE(this->buffer.Empty());
}

TYPED_TEST(RingBufferTest, PushPopOrder) {
  this->buffer.Push(1);
  this->buffer.Push(2);
  this->buffer.Push(3);

  EXPECT_EQ(this->buffer.PeekBack(), 1);
  this->buffer.Pop();
  EXPECT_EQ(this->buffer.PeekBack(), 2);
  this->buffer.Pop();
  EXPECT_EQ(this->buffer.PeekBack(), 3);
  this->buffer.Pop();
  EXPECT_TRUE(this->buffer.Empty());
}

}  // namespace somnia
