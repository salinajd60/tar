#include "somnia/history/log_bloom_filter.h"
#include "somnia/storage/storage_database.h"
#include "somnia/test/common.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <cstdint>
#include <random>
#include <vector>

using namespace somnia;
using namespace somnia::history;

struct BloomFilterTest : ::testing::Test {
  using Key = std::size_t;
  using Value = std::size_t;

  StorageDatabase storage_database{NewTestWorkDir("ice"), {}};
  LogBloomFilter filter{storage_database};
  std::vector<std::uint8_t> current_key;

  void IncrementKey() {
    if (current_key.empty() || current_key.back() == 255) {
      current_key.push_back(1);
      return;
    }
    ++current_key.back();
  }

  std::vector<uint8_t> GenerateKey(std::size_t key_size = 100) {
    std::random_device rd;
    std::mt19937 gen{rd()};

    std::uniform_int_distribution<size_t> size_dist{1, key_size};
    std::size_t size = size_dist(gen);
    std::uniform_int_distribution<uint8_t> byte_dist{0, 255};

    std::vector<uint8_t> key(size);
    for (size_t i = 0; i < size; ++i) {
      key[i] = byte_dist(gen);
    }

    return key;
  }

  ALLOW_OVERFLOW void AddOptimalBlocks(std::size_t num_blocks) {
    std::size_t current_num_blocks = filter.current_filter.range.end_block_number + 1;
    if (current_num_blocks == std::numeric_limits<std::size_t>::max()) {
      current_num_blocks = 0;
    }
    for (std::size_t i = current_num_blocks; i < current_num_blocks + num_blocks;) {
      filter.AddBlock(i);
      while (!filter.current_filter.filter.IsOptimal()) {
        filter.AddKey(i, GenerateKey());
      }
      filter.Store(filter.current_filter);
      i = filter.current_filter.range.end_block_number + 1;
    }
    storage_database.SetSmashData(
        StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER),
        filter.current_filter.range.end_block_number);
  }

  ALLOW_OVERFLOW void AddKeys(std::size_t num_blocks, std::size_t keys_per_block) {
    std::size_t current_num_blocks = filter.current_filter.range.end_block_number + 1;
    if (current_num_blocks == std::numeric_limits<std::size_t>::max()) {
      current_num_blocks = 0;
    }
    for (std::size_t i = current_num_blocks; i < current_num_blocks + num_blocks;) {
      filter.AddBlock(i);
      for (size_t j = 0; j < keys_per_block; ++j) {
        IncrementKey();
        filter.AddKey(i, current_key);
        if (filter.current_filter.filter.IsOptimal()) {
          break;
        }
      }
      i = filter.current_filter.range.end_block_number + 1;
    }
    storage_database.SetSmashData(
        StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER),
        filter.current_filter.range.end_block_number);
  }

  void TestIterators(LogBloomFilter filter_, LedgerBlockNumber start_block,
                     LedgerBlockNumber end_block,
                     const std::vector<Optional<std::vector<LogBloomFilter::Key>>>& topics) {
    auto it = std::begin(filter_);
    auto end = std::end(filter_);
    ASSERT_TRUE(it != end);
    while (++it != end) {
    }
    ASSERT_EQ(it, end);

    it = filter_.begin(topics);
    end = std::end(filter_);
    ASSERT_TRUE(it != end);
    while (++it != end) {
    }
    ASSERT_EQ(it, end);

    it = filter_.begin(start_block, end_block, topics);
    end = std::end(filter_);
    ASSERT_TRUE(it != end);
    while (++it != end) {
    }
    ASSERT_EQ(it, end);
  }
};

TEST_F(BloomFilterTest, EmptyFilter) {
  ASSERT_EQ(LogBloomFilter::kBloomFilterTotalNumBits, std::numeric_limits<std::uint16_t>::max());
  ASSERT_EQ(LogBloomFilter::kBloomFilterBitsPerEntry, 10);
  ASSERT_EQ(LogBloomFilter::kMaxRangeSize, 100);
  ASSERT_TRUE(filter.current_filter.IsDefault());

  // Flush should do anything with a default current filter.
  filter.Flush();
  LogBloomFilter::BlockRangeBloomFilter f =
      filter.Load(std::numeric_limits<LedgerBlockNumber>::max());
  ASSERT_TRUE(f.IsDefault());
}

TEST_F(BloomFilterTest, LoadTest) {
  // There should be nothing to load.
  filter.Load(0);
  ASSERT_TRUE(filter.current_filter.IsDefault());

  filter.AddBlock(0);
  filter.Flush();
  filter.current_filter = {};

  filter.Load(filter.current_filter, 0);
  ASSERT_TRUE(filter.current_filter.range.start_block_number <= 0);
  ASSERT_TRUE(filter.current_filter.range.end_block_number >= 0);
  ASSERT_FALSE(filter.current_filter.IsDefault());

  // Calling load again should change nothing
  filter.Load(filter.current_filter, 0);
  ASSERT_TRUE(filter.current_filter.range.start_block_number <= 0);
  ASSERT_TRUE(filter.current_filter.range.end_block_number >= 0);
  ASSERT_FALSE(filter.current_filter.IsDefault());
}

TEST_F(BloomFilterTest, LoadTest_MissingFilter) {
  LedgerBlockNumber block_number = 0;
  storage_database.SetSmashData(
      StorageKey::KeyFromInt(
          StorageKeyType::HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK,
          block_number),
      block_number);
  LogBloomFilter::BlockRangeBloomFilter missing_filter = filter.Load(0);
  ASSERT_TRUE(missing_filter.IsDefault());

  missing_filter = filter.Load(0, true);
  ASSERT_FALSE(missing_filter.IsDefault());
}

TEST_F(BloomFilterTest, OneBlock_NonOptimal) {
  AddKeys(1, 2);
  ASSERT_TRUE(filter.current_filter.range.start_block_number <= 0);
  ASSERT_TRUE(filter.current_filter.range.end_block_number >= 0);
  ASSERT_FALSE(filter.current_filter.filter.IsOptimal());

  TestIterators(filter, 0, 1, {});
}

TEST_F(BloomFilterTest, OneBlock_Optimal) {
  AddOptimalBlocks(1);

  for (auto it = std::begin(filter); it != std::end(filter); ++it) {
    ASSERT_TRUE(it.current_filter.range.start_block_number <= it.block_number);
    ASSERT_TRUE(it.current_filter.range.end_block_number >= it.block_number);
    ASSERT_TRUE(it.current_filter.filter.IsOptimal());
  }

  TestIterators(filter, 0, 1, {});
}

TEST_F(BloomFilterTest, TenThousandBlocks_NonOptimal) {
  AddKeys(10000, 2);
  ASSERT_TRUE(filter.current_filter.range.start_block_number <= 9999);
  ASSERT_TRUE(filter.current_filter.range.end_block_number >= 9999);
  ASSERT_FALSE(filter.current_filter.filter.IsOptimal());

  TestIterators(filter, 0, 10000, {});
}

TEST_F(BloomFilterTest, FiveBlocks_Optimal) {
  AddOptimalBlocks(5);

  for (auto it = std::begin(filter); it != std::end(filter); ++it) {
    ASSERT_TRUE(it.current_filter.range.start_block_number <= it.block_number);
    ASSERT_TRUE(it.current_filter.range.end_block_number >= it.block_number);
    ASSERT_TRUE(it.current_filter.filter.IsOptimal());
  }

  TestIterators(filter, 0, 10000, {});
}

TEST_F(BloomFilterTest, FiveBlocks_Optimal_Two_Filters) {
  AddOptimalBlocks(5);

  for (auto it = std::begin(filter); it != std::end(filter); ++it) {
    ASSERT_TRUE(it.current_filter.range.start_block_number <= it.block_number);
    ASSERT_TRUE(it.current_filter.range.end_block_number >= it.block_number);
    ASSERT_TRUE(it.current_filter.filter.IsOptimal());
  }

  TestIterators(filter, 0, 10000, {});

  std::vector<std::uint8_t> key1 = GenerateKey(5000);
  LogBloomFilter filter2{storage_database};

  for (std::size_t i = 3; i < 5; ++i) {
    filter2.AddBlock(i);
    ASSERT_TRUE(filter2.current_filter.range.start_block_number <= i);
    ASSERT_TRUE(filter2.current_filter.range.end_block_number >= i);
    ASSERT_TRUE(filter2.current_filter.filter.IsOptimal());
  }

  filter2.AddBlock(5);
  ASSERT_TRUE(filter2.current_filter.range.start_block_number <= 5);
  ASSERT_TRUE(filter2.current_filter.range.end_block_number >= 5);
  ASSERT_FALSE(filter2.current_filter.filter.IsOptimal());

  TestIterators(filter2, 0, 10000, {});
}

TEST_F(BloomFilterTest, TenThousandBlocks_Search) {
  std::vector<std::uint8_t> key1 = GenerateKey(5000);
  std::vector<std::uint8_t> key2 = GenerateKey(10000);
  std::vector<std::uint8_t> key3 = GenerateKey(1000);

  AddKeys(LogBloomFilter::kMaxRangeSize, 0);
  filter.current_filter.filter.Add(key3);

  AddKeys(LogBloomFilter::kMaxRangeSize, 0);
  filter.current_filter.filter.Add(key1);

  AddKeys(LogBloomFilter::kMaxRangeSize, 0);

  AddKeys(LogBloomFilter::kMaxRangeSize, 0);
  filter.current_filter.filter.Add(key2);
  filter.current_filter.filter.Add(key3);

  auto test = [&](auto start_block, auto end_block,
                  const std::vector<Optional<std::vector<LogBloomFilter::Key>>>& topics,
                  auto expected_count) {
    auto begin = filter.begin(start_block, end_block, topics);
    auto end = filter.end();
    std::unordered_set<std::size_t> filter_indices;
    for (auto it = begin; it != end; ++it) {
      filter_indices.emplace(it.current_filter.range.start_block_number);
    }
    ASSERT_EQ(filter_indices.size(), expected_count);
  };

  test(0, 10000, {{std::vector<LogBloomFilter::Key>{key1, key2}}}, 2);
  test(0, 10000,
       {{std::vector<LogBloomFilter::Key>{key1}}, {std::vector<LogBloomFilter::Key>{key2}}}, 0);
  test(0, 10000,
       {{std::vector<LogBloomFilter::Key>{key2}}, {std::vector<LogBloomFilter::Key>{key3}}}, 1);
  test(0, 10000,
       {{std::vector<LogBloomFilter::Key>{key3}}, {std::vector<LogBloomFilter::Key>{key1, key2}}},
       1);
  test(0, 10000, {{std::vector<LogBloomFilter::Key>{key2, key3}}}, 2);
  test(LogBloomFilter::kMaxRangeSize + 1, 2 * LogBloomFilter::kMaxRangeSize - 1,
       {{std::vector<LogBloomFilter::Key>{key3}}}, 0);
  test(2 * LogBloomFilter::kMaxRangeSize + 1, 4 * LogBloomFilter::kMaxRangeSize,
       {{std::vector<LogBloomFilter::Key>{key3}}}, 1);
}
