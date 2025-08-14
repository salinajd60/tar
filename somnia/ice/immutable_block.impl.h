#include "somnia/ice/common.h"
#include "somnia/ice/immutable_block.h"
#include "somnia/ice/linear_regression.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"
#include "somnia/lib/result.h"
#include <algorithm>
#include <optional>

namespace somnia::ice::internal {

inline std::vector<std::uint64_t> kLatencyBuckets = {1,    10,   100,  300,   800,   1000,  1500,
                                                     2000, 4000, 6000, 10000, 50000, 100000};
inline HistogramMetric<std::uint64_t> kImmutableBlockReadLatencyMicros{
    "ice_immutable_block_read_latency_us", {}, kLatencyBuckets};
inline HistogramMetric<std::uint64_t> kImmutableBlockSlotPageReadLatencyMicros{
    "ice_immutable_block_slot_page_read_latency_us", {}, kLatencyBuckets};
inline HistogramMetric<std::uint64_t> kNumSlotPagesPerRead{
    "ice_immutable_block_num_slot_pages_read_per_read", {}, {1, 3, 10, 30, 100, 300, 1000, 3000}};

bool ImmutableBlock::CouldContain(ByteSpanConst key) const {
  RELEASE_ASSERT(key.size() == header.key_size_bytes);
  return bloom_filter->CouldExist(key);
}

Optional<std::vector<std::uint8_t>> ImmutableBlock::Get(ByteSpanConst key) const {
  RELEASE_ASSERT(key.size() == header.key_size_bytes);

  // Remember the start time.
  auto request_start_time = MonotonicClock::now();

  // Estimate the slot index which this key could reside in.
  Optional<std::uint64_t> estimated_slot_index = EstimateSlotIndex(key);
  if (!estimated_slot_index) {
    // This key is definitely not in the block.
    return std::nullopt;
  }

  // Then look for the key in the page of slots surrounding this estimated slot index.
  std::uint64_t first_slot_index_of_estimated_page;
  if (*estimated_slot_index > (num_slots_per_slot_page / 2)) {
    first_slot_index_of_estimated_page = *estimated_slot_index - (num_slots_per_slot_page / 2);
  } else {
    first_slot_index_of_estimated_page = 0;
  }
  std::size_t num_pages_read = 0;
  auto result = LookForKey(key, first_slot_index_of_estimated_page, std::nullopt, num_pages_read);
  kNumSlotPagesPerRead.Observe(num_pages_read);

  auto request_duration = MonotonicClock::now() - request_start_time;
  kImmutableBlockReadLatencyMicros.Observe(DurationToUnixMicros(request_duration));
  return result;
}

Hash ImmutableBlock::GetBlockHash() const {
  return block_hash;
}

std::size_t ImmutableBlock::NumElements() const {
  return header.num_elements;
}

ImmutableBlock ImmutableBlock::LoadBlock(const IceParameters& parameters,
                                         const IceVersionedParameters& versioned_parameters,
                                         StorageDatabase& storage_database,
                                         const Hash& block_hash) {
  // Load the block file.
  auto start_time = MonotonicClock::now();
  SnapshottableFile block_file(storage_database.GetDatabaseDirectory());
  block_file.LoadSnapshot(storage_database, block_hash);

  // Then append enough zeros to the local file for the direct I/O reads to succeed.
  std::vector<std::uint8_t> zero_padding;
  zero_padding.resize(RandomAccessFileReader::kDirectModePageSize);
  block_file.Append(zero_padding);

  // Then create the block from this file.
  ImmutableBlock block;
  block.parameters = parameters;
  block.block_hash = block_hash;
  // Open the file in direct mode.
  block.random_access_file_reader = std::make_unique<RandomAccessFileReader>(
      block_file.GetFilePath(), parameters.local_parameters.use_direct_io);

  // Load the block header, which is at the end of the file. The final four bytes of the file
  // contain the size of the serialised block header, so that we know where it starts.
  {
    std::size_t file_size = FileSize(block_file.GetFilePath());

    // Remove the zero padding we added above for direct I/O.
    RELEASE_ASSERT(file_size >= RandomAccessFileReader::kDirectModePageSize);
    file_size -= RandomAccessFileReader::kDirectModePageSize;

    // Load the block header size.
    std::uint32_t block_header_size;
    {
      FileReader reader{block_file.GetFilePath()};
      RELEASE_ASSERT(file_size >= sizeof(std::uint32_t));
      reader.SkipBytes(file_size - sizeof(std::uint32_t));
      RELEASE_ASSERT(reader.ReadStaticType(block_header_size));
    }

    // Use this to load the serialised block header, which is just before its serialised size.
    std::vector<std::uint8_t> serialised_block_header;
    serialised_block_header.resize(block_header_size);
    {
      FileReader reader{block_file.GetFilePath()};
      RELEASE_ASSERT(file_size >= block_header_size + sizeof(std::uint32_t));
      reader.SkipBytes(file_size - block_header_size - sizeof(std::uint32_t));
      RELEASE_ASSERT(reader.ReadSizedData(serialised_block_header));
    }

    // Then use this to load the block header, which has been smash serialised.
    block.header = smash::DeserialiseFromBufferChecked<BlockHeader>(serialised_block_header);
  }

  // Load the hash salt.
  static_assert(sizeof(block.hash_salt) == sizeof(block.header.bloom_hash_salt_bytes));
  memcpy(&block.hash_salt, &block.header.bloom_hash_salt_bytes, sizeof(block.hash_salt));

  // Build the in-memory bloom filter and indices.
  block.BuildInMemoryIndices(versioned_parameters);

  spdlog::info("Loaded immutable block {} with {} elements in {:.2f} seconds.",
               HashToHexString(block_hash), block.header.num_elements,
               DurationToDoubleSeconds(MonotonicClock::now() - start_time));

  return block;
}

inline Result<Optional<std::vector<std::uint8_t>>>
ImmutableBlock::GetValueFromBlock(StorageDatabase& storage_database, const Hash& block_hash,
                                  ByteSpanConst key) {
  // The block hash points to a SnapshottableFile which contains the immutable block data, which are
  // all keys sorted by their UnsaltedHashKey. We look for the key by binary searching this list.
  //
  // First load the header, which is at the end of the file.
  std::size_t file_size =
      TRY(SnapshottableFile::GetFileSizeOfSnapshot(storage_database, block_hash));

  // Load the block header size.
  std::uint32_t block_header_size;
  {
    RELEASE_ASSERT(file_size >= sizeof(std::uint32_t));
    std::vector<std::uint8_t> serialised_block_header_size =
        TRY(SnapshottableFile::ReadDataFromSnapshot(storage_database, block_hash,
                                                    file_size - sizeof(std::uint32_t),
                                                    sizeof(std::uint32_t)));
    RELEASE_ASSERT(serialised_block_header_size.size() == sizeof(std::uint32_t));
    memcpy(&block_header_size, serialised_block_header_size.data(), sizeof(std::uint32_t));
  }

  // Use this to load the serialised block header, which is just before its serialised size.
  std::vector<std::uint8_t> serialised_block_header;
  serialised_block_header.resize(block_header_size);
  {
    RELEASE_ASSERT(file_size >= block_header_size + sizeof(std::uint32_t));
    serialised_block_header = TRY(SnapshottableFile::ReadDataFromSnapshot(
        storage_database, block_hash, file_size - sizeof(std::uint32_t) - block_header_size,
        block_header_size));
  }

  // Then use this to load the block header, which has been smash serialised.
  BlockHeader header = smash::DeserialiseFromBufferChecked<BlockHeader>(serialised_block_header);
  if (header.num_elements == 0) {
    // This block contains no elements so does not contain this key.
    return std::nullopt;
  }

  // We then split the keys up into "batches", and search to find the "batch" that contains this
  // key. This is a tradeoff to reduce the number of reads made vs the size of each read.
  //
  // We run a linear search from an initial guess, as we know the unsalted hashes of each key are
  // approximately uniformly distributed between 0 and 2^64, so our initial guess should be good,
  // and we also know the direction of travel as the keys are sorted by their unsalted key hash.
  std::size_t num_keys_per_batch =
      SnapshottableFile::kChunkSizeBytes / (header.key_size_bytes + header.value_size_bytes);
  std::size_t total_num_batches = IntCeilDiv(header.num_elements, num_keys_per_batch);

  // Guess the initial batch index by scaling the search hash.
  std::uint64_t search_hash = UnsaltedHashKey(key);
  double linear_estimate = static_cast<double>(search_hash) /
      static_cast<double>(std::numeric_limits<std::uint64_t>::max());
  std::size_t current_batch_index =
      std::floor(linear_estimate * static_cast<double>(total_num_batches));
  current_batch_index = std::min(current_batch_index, total_num_batches - 1);

  // Then linearly scan the batches in a fixed direction.
  Optional<bool> travelling_forwards;
  while (true) {
    // Calculate the byte range of this batch.
    std::uint64_t batch_start_key_index = current_batch_index * num_keys_per_batch;
    std::uint64_t batch_end_key_index =
        std::min((current_batch_index + 1) * num_keys_per_batch, header.num_elements);
    std::uint64_t batch_start_byte_index =
        batch_start_key_index * (header.key_size_bytes + header.value_size_bytes);
    std::uint64_t batch_end_byte_index =
        batch_end_key_index * (header.key_size_bytes + header.value_size_bytes);
    RELEASE_ASSERT(batch_start_byte_index <= batch_end_byte_index);
    RELEASE_ASSERT(batch_start_byte_index <= file_size);
    RELEASE_ASSERT(batch_end_byte_index <= file_size);
    std::uint64_t batch_size_bytes = batch_end_byte_index - batch_start_byte_index;

    // Then load that middle batch.
    std::vector<std::uint8_t> batch_data = TRY(SnapshottableFile::ReadDataFromSnapshot(
        storage_database, block_hash, batch_start_byte_index, batch_size_bytes));
    RELEASE_ASSERT(batch_data.size() % (header.key_size_bytes + header.value_size_bytes) == 0);
    RELEASE_ASSERT(batch_data.size() >= header.key_size_bytes + header.value_size_bytes);

    // And determine if the key is within this range.
    ByteSpanConst first_key{batch_data.data(), header.key_size_bytes};
    ByteSpanConst last_key{
        batch_data.data() + batch_data.size() - header.key_size_bytes - header.value_size_bytes,
        header.key_size_bytes};
    RELEASE_ASSERT(UnsaltedHashKey(first_key) <= UnsaltedHashKey(last_key));

    if (search_hash >= UnsaltedHashKey(first_key) && search_hash <= UnsaltedHashKey(last_key)) {
      // The key is in this batch if it exists. Scan the batch.
      std::uint64_t num_keys_in_batch =
          batch_data.size() / (header.key_size_bytes + header.value_size_bytes);
      for (std::size_t i = 0; i < num_keys_in_batch; i++) {
        ByteSpanConst key_in_batch{
            batch_data.data() + (i * (header.key_size_bytes + header.value_size_bytes)),
            header.key_size_bytes};
        ByteSpanConst value_in_batch{key_in_batch.data() + header.key_size_bytes,
                                     header.value_size_bytes};
        if (SpanDeepEquals(key_in_batch, key)) {
          // This is our key.
          return std::vector<std::uint8_t>{value_in_batch.begin(), value_in_batch.end()};
        }
      }

      // If the key was in this block, it would be within this batch, but it was not found, meaning
      // the key is not in this block.
      return std::nullopt;
    }

    if (!travelling_forwards) {
      // Set the direction we need to travel based on the search key vs this block.
      travelling_forwards = search_hash > UnsaltedHashKey(last_key);
    }

    if (*travelling_forwards) {
      // The key is after this batch, if it exists.
      if (current_batch_index + 1 == total_num_batches) {
        // We are already at the end, so the key must not exist in this block.
        return std::nullopt;
      }
      current_batch_index++;
    } else {
      // The key is before this batch, if it exists.
      if (current_batch_index == 0) {
        // We are already at the beginning, so the key must not exist in this block.
        return std::nullopt;
      }
      current_batch_index--;
    }
  }
}

void ImmutableBlock::BuildInMemoryIndices(const IceVersionedParameters& versioned_parameters) {
  // Set the size per slot, based on the header.
  slot_size_bytes = header.key_size_bytes + header.value_size_bytes;

  num_slots_per_slot_page = std::max<std::uint64_t>(1, kSlotPageSizeBytes / slot_size_bytes);

  // Find the bloom filter salt.
  IceLocalSalt bloom_salt = hash_salt;
  if (versioned_parameters.enable_predictable_cache_miss_gas) {
    // After we enabled predictable cache miss gas, we require an attacker to not be able to know
    // the specific false positives of each bloom filter. We therefore locally randomise the bloom
    // salt on each node (so even if they could find this on all nodes the nodes would not have the
    // same false positives).
    bloom_salt = GetLocalRandomisedSalt();
  }

  // Create the bloom filter.
  bloom_filter =
      std::make_unique<BloomFilter>(header.num_elements, header.bloom_bits_per_element, bloom_salt);

  // Create the lambda to build the segments. We run this in parallel with building the bloom
  // filter using a parallel for below.
  auto build_segments_worker = [&] {
    // Calculate the desired number of segments for this block.
    std::size_t num_segments = IntCeilDiv(header.num_elements, kTargetNumSlotsPerSegment);
    num_segments = std::min(num_segments, kMaximumNumSegments);

    // And the number of slots per segment.
    std::size_t num_slots_per_segment = IntCeilDiv(header.num_elements, num_segments);
    std::size_t num_slots_in_current_segment = 0;
    std::size_t next_slot_index = 0;
    UnsaltedHash previous_key_hash = 0;
    StreamingLinearRegression current_segment_regression;
    segments.clear();
    segments.emplace_back();
    ForEachFullSlot([&](const SlotView& slot) {
      // Add this slot to the current segment.
      UnsaltedHash key_hash = UnsaltedHashKey(slot.key);
      // The keys must be sorted by their unsalted hash.
      RELEASE_ASSERT(key_hash >= previous_key_hash);
      current_segment_regression.AddSample(static_cast<double>(key_hash),
                                           static_cast<double>(next_slot_index));
      if (num_slots_in_current_segment == 0) {
        segments.back().minimum_hash = key_hash;
      }
      segments.back().maximum_hash = key_hash;
      next_slot_index++;
      num_slots_in_current_segment++;
      previous_key_hash = key_hash;

      // Then see if we need to create a new segment.
      if (num_slots_in_current_segment >= num_slots_per_segment) {
        // Finalise the regression of the last segment.
        segments.back().slot_index_estimator = current_segment_regression.Finalise();

        // Then add a new segment.
        segments.emplace_back();

        // And reset the data for the new segment.
        num_slots_in_current_segment = 0;
        current_segment_regression = {};
      }
    });
    RELEASE_ASSERT(next_slot_index == header.num_elements);

    // Finalise the final segment.
    segments.back().slot_index_estimator = current_segment_regression.Finalise();

    if (num_slots_in_current_segment == 0) {
      // The final segment had no elements.
      segments.pop_back();
    }

    RELEASE_ASSERT(std::is_sorted(
        segments.begin(), segments.end(),
        [](const auto& a, const auto& b) { return a.maximum_hash < b.maximum_hash; }));
  };

  // And create the worker lambda to concurrently build the bloom filter.
  std::size_t num_bloom_workers = IntCeilDiv<std::size_t>(std::thread::hardware_concurrency(), 2);
  std::size_t num_slots_per_bloom_worker = IntCeilDiv(header.num_elements, num_bloom_workers);
  BloomFilterThreadSafeWrapper bloom_filter_wrapper{*bloom_filter};
  auto build_bloom_worker = [&](std::size_t worker_index) {
    // Calculate the slot range for this worker.
    std::size_t start_slot_index = worker_index * num_slots_per_bloom_worker;
    std::size_t end_slot_index = start_slot_index + num_slots_per_bloom_worker;
    start_slot_index = std::min(start_slot_index, header.num_elements);
    end_slot_index = std::min(end_slot_index, header.num_elements);

    // Then add the slots in this range.
    ForEachFullSlotInRange(start_slot_index, end_slot_index, [&](const SlotView& slot) {
      // Add the key to the bloom filter. This is thread safe with the other workers.
      bloom_filter_wrapper.Add(slot.key);
    });
  };

  // Then run the workers in a parallel for.
  ParallelForEachOnNewThreads(num_bloom_workers + 1, [&](std::size_t worker_index) {
    if (worker_index == num_bloom_workers) {
      // Run the worker which builds the segments.
      build_segments_worker();
    } else {
      // Run the worker that builds the bloom filters.
      build_bloom_worker(worker_index);
    }
  });
}

void ImmutableBlock::DebugPrintBlock() {
  spdlog::info("Block at {} has {} elements", random_access_file_reader->GetFilePath(),
               header.num_elements);
  ForEachFullSlot(
      [&](const SlotView& slot) { spdlog::info("\tSlot {} -> {}", slot.key, slot.value); });
}

void ImmutableBlock::AssertBlocksAreEquivalent(const ImmutableBlock& other) const {
  RELEASE_ASSERT(header.num_elements == other.header.num_elements);
  RELEASE_ASSERT(header.bloom_hash_salt_bytes == other.header.bloom_hash_salt_bytes);
  RELEASE_ASSERT(hash_salt == other.hash_salt);
  RELEASE_ASSERT(block_hash == other.block_hash);

  UnorderedMap<std::string, std::string> our_values;
  UnorderedMap<std::string, std::string> other_values;
  ForEachFullSlot([&](const SlotView& slot) {
    RELEASE_ASSERT(!our_values.count(BytesToString(slot.key)));
    our_values.emplace(BytesToString(slot.key), BytesToString(slot.value));
  });
  other.ForEachFullSlot([&](const SlotView& slot) {
    RELEASE_ASSERT(!other_values.count(BytesToString(slot.key)));
    other_values.emplace(BytesToString(slot.key), BytesToString(slot.value));
  });
  RELEASE_ASSERT(our_values == other_values);
}

void ImmutableBlock::ForEachKey(FunctionView<void(ByteSpanConst)> callback) const {
  ForEachFullSlot([&](const SlotView& slot) { callback(slot.key); });
}

ImmutableBlock::UnsaltedHash ImmutableBlock::UnsaltedHashKey(ByteSpanConst key) {
  // We use wyhash with a constant salt as it is fast and stable.
  return wyhash::hash(key, wyhash::kDefaultSalt);
}

Optional<std::uint64_t> ImmutableBlock::EstimateSlotIndex(ByteSpanConst key) const {
  if (segments.empty()) {
    // We have no keys.
    return std::nullopt;
  }

  // First find the unsalted hash of this key.
  UnsaltedHash unsalted_hash = UnsaltedHashKey(key);

  // Then run a binary search to find the segment which this key resides in.
  auto segment_it = std::lower_bound(
      segments.begin(), segments.end(), Segment{unsalted_hash, unsalted_hash, {}},
      [](const Segment& a, const Segment& b) { return a.maximum_hash < b.maximum_hash; });
  if (segment_it == segments.end()) {
    // This key is past the last segment's maximum value, so the key cannot be in the block.
    DEBUG_ASSERT(segments.back().maximum_hash < unsalted_hash);
    return std::nullopt;
  }

  // Find the segment which this key could reside in.
  const Segment& potential_segment = *segment_it;
  DEBUG_ASSERT(unsalted_hash <= potential_segment.maximum_hash);
  if (unsalted_hash < potential_segment.minimum_hash) {
    // The key is outside the bounds of this segment, so the key cannot be in the block.
    return std::nullopt;
  }

  // The key is within the bounds of this segment. Estimate the actual slot index using a linear
  // model.
  double estimated_slot_index =
      potential_segment.slot_index_estimator.Evaluate(static_cast<double>(unsalted_hash));

  // And clamp this to our actual slot range.
  return std::clamp<std::int64_t>(std::round<std::int64_t>(estimated_slot_index), 0,
                                  header.num_elements - 1);
}

std::uint64_t ImmutableBlock::ByteIndexOfSlot(std::uint64_t slot_index) const {
  return slot_index * slot_size_bytes;
}

Optional<std::vector<std::uint8_t>> ImmutableBlock::LookForKey(ByteSpanConst key,
                                                               std::uint64_t first_slot_index,
                                                               Optional<bool> search_direction,
                                                               std::size_t& num_pages_read) const {
  // Load the slot page.
  auto [page_slots, backing_storage] = LoadSlotPage(first_slot_index);
  num_pages_read++;

  // Determine if the key is within the bounds of this page of slots.
  UnsaltedHash key_hash = UnsaltedHashKey(key);
  UnsaltedHash minimum_hash = UnsaltedHashKey(page_slots.front().key);
  UnsaltedHash maximum_hash = UnsaltedHashKey(page_slots.back().key);

  RELEASE_ASSERT(minimum_hash <= maximum_hash);
  if (key_hash < minimum_hash) {
    // The key is before all slots in this page.
    if (search_direction && *search_direction) {
      // We are already searching incrementing pages, so if the slot is before this
      // page and after the previous page, it does not exist.
      return std::nullopt;
    }

    if (first_slot_index == 0) {
      // This was already the first slot page, so the key must not exist.
      return std::nullopt;
    }

    // Otherwise look in the previous page.
    std::uint64_t lower_page_slot_index =
        first_slot_index > num_slots_per_slot_page ? first_slot_index - num_slots_per_slot_page : 0;
    return LookForKey(key, lower_page_slot_index, false, num_pages_read);
  }

  if (key_hash > maximum_hash) {
    // The key is after all slots in this page.
    if (search_direction && !*search_direction) {
      // We are already searching decrementing pages, so if the slot is after this
      // page and before the previous page, it does not exist.
      return std::nullopt;
    }

    if (first_slot_index + num_slots_per_slot_page >= header.num_elements) {
      // This was already the last slot page, so the key must not exist.
      return std::nullopt;
    }

    // Otherwise look in the next page.
    return LookForKey(key, first_slot_index + num_slots_per_slot_page, true, num_pages_read);
  }

  // The key could be in this slot page. Linear scan to find the key.
  for (const SlotView& slot : page_slots) {
    if (SpanDeepEquals(slot.key, key)) {
      return std::vector<std::uint8_t>{slot.value.begin(), slot.value.end()};
    }
  }

  // The key is not in this slot page, but is within the bounds of the page. The key
  // therefore does not exist.
  return std::nullopt;
}

std::pair<std::vector<ImmutableBlock::SlotView>, RandomAccessFileReader::AlignedVector>
ImmutableBlock::LoadSlotPage(std::uint64_t first_slot_index) const {
  // Lookup the page of num_slots_per_slot_page slots.
  std::size_t num_slots_in_page = num_slots_per_slot_page;
  if (first_slot_index + num_slots_per_slot_page > header.num_elements) {
    num_slots_in_page = header.num_elements - first_slot_index;
  }
  std::uint64_t first_byte_index = ByteIndexOfSlot(first_slot_index);
  std::uint64_t num_bytes_in_page = num_slots_in_page * slot_size_bytes;

  // Align the bytes to the direct I/O page size.
  std::uint64_t aligned_first_byte_index = RandomAccessFileReader::kDirectModePageSize *
      (first_byte_index / RandomAccessFileReader::kDirectModePageSize);
  RELEASE_ASSERT(aligned_first_byte_index <= first_byte_index);
  std::uint64_t aligned_num_bytes_in_page =
      num_bytes_in_page + first_byte_index - aligned_first_byte_index;
  aligned_num_bytes_in_page = RandomAccessFileReader::kDirectModePageSize *
      IntCeilDiv(aligned_num_bytes_in_page, RandomAccessFileReader::kDirectModePageSize);

  // Run the read.
  RandomAccessFileReader::AlignedVector aligned_page_data;
  aligned_page_data.resize(aligned_num_bytes_in_page);
  kImmutableBlockSlotPageReadLatencyMicros.Observe(TimeMicros([&] {
    EXPECT(random_access_file_reader->Read(aligned_first_byte_index, aligned_page_data));
  }));

  // Unalign the page data.
  RELEASE_ASSERT(aligned_first_byte_index <= first_byte_index);
  RELEASE_ASSERT(first_byte_index - aligned_first_byte_index < aligned_page_data.size());
  RELEASE_ASSERT(aligned_page_data.size() >= num_bytes_in_page);
  ByteSpanConst page_data{&aligned_page_data[first_byte_index - aligned_first_byte_index],
                          num_bytes_in_page};

  // Then load this as a span of slot views.
  std::vector<SlotView> slots;
  RELEASE_ASSERT(page_data.size() % slot_size_bytes == 0);
  slots.resize(page_data.size() / slot_size_bytes);
  for (std::size_t i = 0; i < slots.size(); i++) {
    SlotView& slot = slots[i];
    slot.key = ByteSpanConst{&page_data[slot_size_bytes * i], header.key_size_bytes};
    slot.value = ByteSpanConst{&page_data[slot_size_bytes * i + header.key_size_bytes],
                               header.value_size_bytes};
  }
  return {std::move(slots), std::move(aligned_page_data)};
}

template <typename Func>
void ImmutableBlock::ForEachFullSlot(Func&& func) const {
  ForEachFullSlotInRange(0, header.num_elements, std::forward<Func>(func));
}

template <typename Func>
void ImmutableBlock::ForEachFullSlotInRange(std::size_t from_slot_index, std::size_t to_slot_index,
                                            Func&& func) const {
  // Iterate reading through the entire file.
  FileReader file_reader{random_access_file_reader->GetFilePath()};

  // Keep a buffer for the slot's key and value.
  std::vector<std::uint8_t> key;
  std::vector<std::uint8_t> value;
  key.resize(header.key_size_bytes);
  value.resize(header.value_size_bytes);

  // Skip to the first slot we want to iterate from.
  file_reader.SkipBytes((header.key_size_bytes + header.value_size_bytes) * from_slot_index);

  // Then load the bytes for each slot.
  for (std::size_t slot_index = from_slot_index; slot_index < to_slot_index; slot_index++) {
    RELEASE_ASSERT(file_reader.ReadSizedData(key));
    RELEASE_ASSERT(file_reader.ReadSizedData(value));

    // And give the callback the slot.
    SlotView slot;
    slot.key = key;
    slot.value = value;
    func(slot);
  }
}

}  // namespace somnia::ice::internal