#include "somnia/history/log_bloom_filter.h"

namespace somnia::history {

LogBloomFilter::LogBloomFilter(StorageDatabase& storage_database_)
: storage_database{storage_database_} {}

void LogBloomFilter::Flush() {
  if (current_filter.IsDefault()) {
    return;
  }
  Store(current_filter);
}

void LogBloomFilter::Store(const BlockRangeBloomFilter& filter) {
  storage_database.SetSmashData(StorageKey::KeyFromInt(StorageKeyType::HISTORICAL_BLOOM_FILTER,
                                                       filter.range.start_block_number),
                                filter);

  for (std::size_t i = filter.range.start_block_number; i <= filter.range.end_block_number; ++i) {
    storage_database.SetSmashData(
        StorageKey::KeyFromInt(
            StorageKeyType::HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK, i),
        filter.range.start_block_number);
  }
}

void LogBloomFilter::Load(BlockRangeBloomFilter& filter, LedgerBlockNumber block_number,
                          bool create_if_missing) {
  // If the filter is in a defaulted state, that means we haven't loaded anything.
  // Try loading it from the storage database.
  if (filter.IsDefault()) {
    filter = Load(block_number, create_if_missing);
    return;
  }

  // If the block_number is within the given filter, that block_number belongs to that
  // filter.
  if (filter.range.start_block_number <= block_number &&
      filter.range.end_block_number >= block_number) {
    return;
  }

  // If the block_number is immediately following the end_block_number of the filter,
  // and the filter is not optimal, add this block to the filter.
  if (!filter.filter.IsOptimal() &&
      filter.range.end_block_number - filter.range.start_block_number < kMaxRangeSize) {
    RELEASE_ASSERT(filter.range.end_block_number + 1 == block_number);
    filter.range.end_block_number = block_number;
    return;
  }

  // If we have made it here, that means the filter given is optimal or this block_number
  // would not belong to this filter.  Store the given filter as it is done and
  // create a new filter with the block_number added to it.
  Store(filter);
  filter = Load(block_number, create_if_missing);
}

LogBloomFilter::BlockRangeBloomFilter LogBloomFilter::Load(LedgerBlockNumber block_number,
                                                           bool create_if_missing) {
  Optional<LedgerBlockNumber> start_block =
      storage_database.GetSmashData<LedgerBlockNumber>(StorageKey::KeyFromInt(
          StorageKeyType::HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK,
          block_number));

  if (!start_block && !create_if_missing) {
    return {};
  } else if (!start_block) {
    start_block = block_number;
  }

  Optional<BlockRangeBloomFilter> filter = storage_database.GetSmashData<BlockRangeBloomFilter>(
      StorageKey::KeyFromInt(StorageKeyType::HISTORICAL_BLOOM_FILTER, *start_block));

  if (!filter && !create_if_missing) {
    return {};
  } else if (!filter) {
    filter = BlockRangeBloomFilter{
        .range = {.start_block_number = block_number, .end_block_number = block_number}};
  }

  return *filter;
}

void LogBloomFilter::AddBlock(LedgerBlockNumber block) {
  Load(current_filter, block, true);
}

void LogBloomFilter::AddKey(LedgerBlockNumber block, const Key& key) {
  // The overloaded version of Add must be called before this!!!!
  RELEASE_ASSERT(!current_filter.IsDefault());
  current_filter.filter.Add(key);
}

bool LogBloomFilter::CouldExist(
    const std::vector<Optional<std::vector<ByteSpanConst>>>& topics) const {
  return CouldExist(current_filter.filter, topics);
}

LogBloomFilter::const_iterator LogBloomFilter::begin() {
  LedgerBlockNumber end_block = storage_database.GetSmashDataOrDefault<LedgerBlockNumber>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), 0);
  return begin(0, end_block + 1, {});
}

LogBloomFilter::const_iterator
LogBloomFilter::begin(const std::vector<Optional<std::vector<Key>>>& topics) {
  LedgerBlockNumber end_block = storage_database.GetSmashDataOrDefault<LedgerBlockNumber>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), 0);
  return begin(0, end_block + 1, topics);
}

LogBloomFilter::const_iterator
LogBloomFilter::begin(LedgerBlockNumber start_block, LedgerBlockNumber end_block,
                      const std::vector<Optional<std::vector<Key>>>& topics) {
  LedgerBlockNumber block_number = std::numeric_limits<LedgerBlockNumber>::max();
  BlockRangeBloomFilter filter;

  ForEachUntil(start_block, end_block, [&](auto& filter_, auto filter_index) {
    if (filter.range.end_block_number < start_block) {
      // Keep looping until we reach the range that contains our start block
      return false;
    }
    if (CouldExist(filter_.filter, topics)) {
      // Either we have no topics to search on, which means we check each block.
      // Or the topics we have are found within this filter.
      // Found the begin block.
      block_number = std::max(start_block, filter_.range.start_block_number);
      filter = std::move(filter_);
      return true;
    }
    if (end_block <= filter_.range.end_block_number) {
      // Finish looping once we reach our end block.
      block_number = end_block;
      filter = std::move(filter_);
      return true;
    }
    return false;
  });

  LedgerBlockNumber end_storage_block = storage_database.GetSmashDataOrDefault<LedgerBlockNumber>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), 0);

  if (block_number >= end_block || block_number > end_storage_block) {
    // This indicates that there is no filter that contains this block_number
    return end();
  }

  return iterator{.parent = const_cast<LogBloomFilter*>(this),
                  .current_filter = std::move(filter),
                  .block_number = block_number,
                  .end_block_number = end_block,
                  .topics = topics};
}

LogBloomFilter::const_iterator LogBloomFilter::end() {
  return iterator{
      .parent = const_cast<LogBloomFilter*>(this),
  };
}

LogBloomFilter::iterator::reference LogBloomFilter::iterator::operator*() const {
  return block_number;
}

LogBloomFilter::iterator::pointer LogBloomFilter::iterator::operator->() const {
  return &block_number;
}

bool LogBloomFilter::iterator::CouldExist() const {
  return LogBloomFilter::CouldExist(current_filter.filter, topics);
}

void LogBloomFilter::iterator::MoveNext() {
  // If we are at the `end` iterator, just return because
  // the following `++block_number` will cause us to overflow.
  if (block_number == std::numeric_limits<LedgerBlockNumber>::max()) {
    return;
  }

  ++block_number;
  while (block_number < end_block_number) {
    // The process here is:
    // 1.  Check if the block number is in the parent's current_filter.  The parent
    //     could be generating a new filter that hasn't been save yet.
    // 2.  Check if the block number is not within the iterators current_filter.
    //     If not load it from the storage database.
    // 3.  Otherwise, use the iterators current_filter.
    if (parent->current_filter.range.start_block_number <= block_number &&
        parent->current_filter.range.end_block_number >= block_number) {
      current_filter = parent->current_filter;
    } else if (!(current_filter.range.start_block_number <= block_number &&
                 current_filter.range.end_block_number >= block_number)) {
      current_filter = parent->Load(block_number);
    }

    if (current_filter.IsDefault()) {
      ++block_number;
      continue;
    }

    if (topics.empty() || CouldExist()) {
      break;
    }

    block_number = current_filter.range.end_block_number + 1;
  }

  if (block_number >= end_block_number) {
    // Set to the "end" iterator.
    block_number = std::numeric_limits<LedgerBlockNumber>::max();
  }
}

LogBloomFilter::iterator& LogBloomFilter::iterator::operator++() {
  MoveNext();
  return *this;
}

LogBloomFilter::iterator LogBloomFilter::iterator::operator++(int) {
  iterator temp = *this;
  MoveNext();
  return temp;
}

bool LogBloomFilter::iterator::operator==(const iterator& other) const {
  return parent == other.parent && block_number == other.block_number;
}

bool LogBloomFilter::iterator::operator!=(const iterator& other) const {
  return !(*this == other);
}

}  // namespace somnia::history