#pragma once

#include "somnia/history/bloom_filter.h"
#include "somnia/storage/storage_database.h"

namespace somnia::history {

// This type represents a linked listed of bloom filters for searching historical blocks.
// Each bloom filter in the list can represent a range of blocks that can be queried against
// for topics.  When that bloom filter indicates a topic could exist within it, that means
// at least one of the blocks is storing that topic.  This type implements the iterable concept
// to expose a common idiom for iterating over all blocks within the linked list of
// filters that might contain the topic being queried for.
struct LogBloomFilter final {
  using Key = ByteSpanConst;
  static constexpr std::uint16_t kBloomFilterTotalNumBits =
      std::numeric_limits<std::uint16_t>::max();
  static constexpr std::uint16_t kBloomFilterBitsPerEntry = 10;
  static constexpr std::uint16_t kMaxRangeSize = 100;

  struct BlockRange {
    LedgerBlockNumber start_block_number{std::numeric_limits<LedgerBlockNumber>::max()};
    LedgerBlockNumber end_block_number{std::numeric_limits<LedgerBlockNumber>::max()};

    bool IsDefault() const {
      return start_block_number == std::numeric_limits<LedgerBlockNumber>::max();
    };

    auto CollectProperties() const {
      return smash::Properties(start_block_number, end_block_number);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(output, "BlockRange(start_block_number: {}, end_block_number: {})",
                            start_block_number, end_block_number);
    }
  };

  struct BlockRangeBloomFilter {
    BlockRange range;
    BloomFilter filter{kBloomFilterTotalNumBits / kBloomFilterBitsPerEntry,
                       kBloomFilterBitsPerEntry};

    bool IsDefault() const {
      return range.IsDefault();
    }

    auto CollectProperties() const {
      return smash::Properties(range, filter);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(output, "BlockRangeBloomFilter(range: {}, filter: {})", range, filter);
    }
  };

  struct iterator final {
    using iterator_category = std::forward_iterator_tag;
    using value_type = LedgerBlockNumber;
    using difference_type = std::ptrdiff_t;
    using pointer = const LedgerBlockNumber*;
    using reference = const LedgerBlockNumber&;

    LogBloomFilter* parent = nullptr;
    BlockRangeBloomFilter current_filter;
    LedgerBlockNumber block_number = std::numeric_limits<LedgerBlockNumber>::max();
    LedgerBlockNumber end_block_number = std::numeric_limits<LedgerBlockNumber>::max();
    std::vector<Optional<std::vector<Key>>> topics;

    void MoveNext();
    bool CouldExist() const;

    reference operator*() const;
    pointer operator->() const;
    iterator& operator++();
    iterator operator++(int);
    bool operator==(const iterator& other) const;
    bool operator!=(const iterator& other) const;
  };

  StorageDatabase& storage_database;
  BlockRangeBloomFilter current_filter;

  LogBloomFilter(StorageDatabase& storage_database_);

  void Flush();
  void Store(const BlockRangeBloomFilter& filter);
  BlockRangeBloomFilter Load(LedgerBlockNumber block_number, bool create_if_missing = false);
  void Load(BlockRangeBloomFilter& filter, LedgerBlockNumber block_number,
            bool create_if_missing = false);
  void AddBlock(LedgerBlockNumber block);
  void AddKey(LedgerBlockNumber block, const Key& key);

  bool CouldExist(const std::vector<Optional<std::vector<ByteSpanConst>>>& topics) const;

  template <typename T = ByteSpanConst>
  static bool CouldExist(const BloomFilter& filter,
                         const std::vector<Optional<std::vector<T>>>& topics) {
    if (!filter.HasAnyKeys()) {
      // The filter has no entries, so this block range has no logs (i.e. it doesn't even match no
      // topics).
      return false;
    }

    for (const auto& topic : topics) {
      if (!topic) {
        // If the topic selector is not set, it matches everything.
        continue;
      }

      // Otherwise the log must match any of the elements in the selector, and it does not match if
      // there are no elements.
      bool matches_any_selector = false;
      for (const auto& key : *topic) {
        if (filter.CouldExist(key)) {
          matches_any_selector = true;
          break;
        }
      }

      if (!matches_any_selector) {
        return false;
      }
    }

    return true;
  }

  using const_iterator = iterator;

  template <typename Filter>
  void ForEachUntil(LedgerBlockNumber start_block, LedgerBlockNumber end_block,
                    Filter&& filter_functor) {
    BlockRangeBloomFilter filter;
    for (std::size_t i = start_block; i <= end_block;) {
      // The process here is:
      // 1.  Check if the block number is in the LogBloomFilter current_filter.  The parent
      //     could be generating a new filter that hasn't been saved yet.
      // 2.  Check if the block number is not within the functions filter.
      //     If not load it from the storage database.
      // 3.  Otherwise, use the functions filter.
      if (current_filter.range.start_block_number <= i &&
          current_filter.range.end_block_number >= i) {
        filter = current_filter;
      } else {
        filter = Load(i);
      }

      // A defaulted filter for this block number means there is no filter for it.
      // We can't assume that this is the end of the iteration though, so just move
      // to the next block number.
      if (filter.IsDefault()) {
        ++i;
        continue;
      }

      if (filter_functor(filter, i)) {
        // Caller indicated that we are done iterating.
        break;
      }

      if (i != 0 && filter.range.end_block_number == filter.range.start_block_number) {
        // This is the last known filter.
        return;
      }

      // We can skip the entire filter.
      i = filter.range.end_block_number + 1;
    }
  }

  template <typename Filter>
  void ForEachUntil(LedgerBlockNumber end_block, Filter&& filter_functor) {
    ForEachUntil(0, end_block, std::forward<Filter>(filter_functor));
  }

  template <typename Filter>
  void ForEachUntil(LedgerBlockNumber start_block, Filter&& filter_functor, std::nullptr_t) {
    LedgerBlockNumber end_block = storage_database.GetSmashDataOrDefault<LedgerBlockNumber>(
        StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), 0);
    ForEachUntil(start_block, end_block, std::forward<Filter>(filter_functor));
  }

  template <typename Filter>
  void ForEachUntil(Filter&& filter_functor) {
    LedgerBlockNumber end_block = storage_database.GetSmashDataOrDefault<LedgerBlockNumber>(
        StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), 0);
    ForEachUntil(0, end_block, std::forward<Filter>(filter_functor));
  }

  const_iterator begin();
  const_iterator begin(const std::vector<Optional<std::vector<Key>>>& topics);
  const_iterator begin(LedgerBlockNumber start_block, LedgerBlockNumber end_block,
                       const std::vector<Optional<std::vector<Key>>>& topics);
  const_iterator end();
};

}  // namespace somnia::history