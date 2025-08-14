#pragma once

#include "somnia/ice/bloom_filter.h"
#include "somnia/ice/common.h"
#include "somnia/ice/linear_regression.h"
#include "somnia/ice/parameters.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/random_access_file_reader.h"

namespace somnia::ice::internal {

// This is an immutable block of key-values which lives on the disk. It is represented
// on disk as an contigous list of keys and values, sorted by their ImmutableBlock::UnsaltedHashKey.
//
// We then split the keys into a number of "segments", with each segment containing thousands of
// adjacent keys. For each segment, we run linear regression to estimate the mapping from unsalted
// hash to slot index in that segment. Running this at lookup time gives us an estimate of the "slot
// index", or location in the file, of the key. We then lookup a number of slots surrounding this
// estimate, and do a simple linear search for our key (looking up adjacent slots if the key could
// be located there).
//
// We sort keys via UnsaltedHashKey so that we end up with a more uniform distribution of keys,
// making the segment linear prediction more effective. The hash is unsalted so that we can
// efficiently merge blocks.
//
// The full API is fully deterministic and agreed across all nodes, however the index itself (which
// guesses the slot index for a key) is not deterministic, and is a (critical) local runtime
// optimisation. This is so that it can easily be improved in the future. The cost of this is that
// we treat an immutable block read as a single disk read no matter how many slot pages were read
// (as not everybody is guaranteed to have the same indexing logic).
//
// The ImmutableBlock's keys and values are opaque fixed size byte strings, instead of a typed
// value. Ice stores Smash serialised values into the block which are backwards and forwards
// compatible, but the key byte string must match precisely for the on-disk format to the query
// format.
struct ImmutableBlock {
  bool CouldContain(ByteSpanConst key) const;
  // For faster reads, the caller should check `CouldContain` before calling `Get`.
  Optional<std::vector<std::uint8_t>> Get(ByteSpanConst key) const;
  Hash GetBlockHash() const;
  std::size_t NumElements() const;
  static ImmutableBlock LoadBlock(const IceParameters& parameters,
                                  const IceVersionedParameters& versioned_parameters,
                                  StorageDatabase& storage_database, const Hash& block_hash);
  // This can be used to load a value from a non-loaded block directly from the storage database,
  // assuming the required data is in the storage database (otherwise this will return an error).
  // This is very innefficient, for faster reads over the same block, load the block using
  // `LoadBlock`.
  static Result<Optional<std::vector<std::uint8_t>>>
  GetValueFromBlock(StorageDatabase& storage_database, const Hash& block_hash, ByteSpanConst key);
  void DebugPrintBlock();
  void AssertBlocksAreEquivalent(const ImmutableBlock& other) const;
  void ForEachKey(FunctionView<void(ByteSpanConst)> callback) const;

private:
  template <typename K, typename V>
  friend struct ImmutableBlockMerger;

  using UnsaltedHash = std::uint64_t;

  // This is a purely in-memory view of a key and value (each a fixed size byte string, whose
  // lengths match the values in the header).
  struct SlotView {
    ByteSpanConst key;
    ByteSpanConst value;
  };

  // This is a header which is smash serialised into the end of the file.
  struct BlockHeader {
    std::uint64_t num_elements;
    std::uint64_t key_size_bytes;
    std::uint64_t value_size_bytes;
    std::array<std::uint8_t, 32> bloom_hash_salt_bytes;
    std::uint64_t bloom_bits_per_element;

    auto CollectProperties() const {
      return smash::Properties(num_elements, key_size_bytes, value_size_bytes,
                               bloom_hash_salt_bytes, bloom_bits_per_element);
    }
  };

  // We split the dataset into N equal segments, and then run linear regression over each segment in
  // order to estimate the slot index that a given key resides at. This data structure forms a local
  // index, so it is not necessarily shared across all nodes (this makes it easier to upgrade this
  // index in the future).
  struct Segment {
    UnsaltedHash minimum_hash;
    UnsaltedHash maximum_hash;
    // This is a linear regression from the UnsaltedHash of each key to the estimated slot index.
    Line2D slot_index_estimator;
  };

  // This is the number of bytes that are read from disk in one go.
  static constexpr std::size_t kSlotPageSizeBytes = 32 * 1024;
  static constexpr std::size_t kTargetNumSlotsPerSegment = 4 * 1024;
  static constexpr std::size_t kMaximumNumSegments = 64ull * 1024 * 1024 / sizeof(Segment);

  IceParameters parameters;
  BlockHeader header;
  std::unique_ptr<RandomAccessFileReader> random_access_file_reader;
  Hash block_hash;
  IceLocalSalt hash_salt;
  std::unique_ptr<BloomFilter> bloom_filter;
  std::vector<Segment> segments;
  std::uint64_t slot_size_bytes;
  // This is the amount of data which is read in from disk at a time.
  std::uint64_t num_slots_per_slot_page;

  static UnsaltedHash UnsaltedHashKey(ByteSpanConst key);
  Optional<std::uint64_t> EstimateSlotIndex(ByteSpanConst key) const;
  std::uint64_t ByteIndexOfSlot(std::uint64_t slot_index) const;

  void BuildInMemoryIndices(const IceVersionedParameters& versioned_parameters);
  // This will look for a key in a page of slots, and search adjacent pages if appropriate.
  Optional<std::vector<std::uint8_t>> LookForKey(ByteSpanConst key, std::uint64_t first_slot_index,
                                                 Optional<bool> search_direction,
                                                 std::size_t& num_pages_read) const;
  std::pair<std::vector<SlotView>, RandomAccessFileReader::AlignedVector>
  LoadSlotPage(std::uint64_t first_slot_index) const;
  template <typename Func>
  void ForEachFullSlot(Func&& func) const;
  template <typename Func>
  void ForEachFullSlotInRange(std::size_t from_slot_index, std::size_t to_slot_index,
                              Func&& func) const;
};

}  // namespace somnia::ice::internal