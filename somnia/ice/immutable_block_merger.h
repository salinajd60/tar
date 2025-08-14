#pragma once

#include "somnia/ice/common.h"
#include "somnia/ice/parameters.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/smash/smash.h"
#include "somnia/smash/type_traits.h"
#include "somnia/storage/snapshottable_file.h"
#include <tuple>

namespace somnia::ice::internal {

// This will merge a number of immutable blocks with the in-memory data, all into a single block.
// ImmutableBlocks store their values in a smash serialised format, and each block could have a
// different "version" of that serialised value, so we reserialise all values into the current
// build's property set, effectively upgrading the values during the merge.
template <typename Key, typename Value>
struct ImmutableBlockMerger {
  static ImmutableBlock
  MergeBlocks(const IceParameters& parameters, const IceVersionedParameters& versioned_parameters,
              StorageDatabase& storage_database, const IceOrderedMap<Key, Value>& in_memory_data,
              const std::vector<const ImmutableBlock*>& blocks, const Hash& random_seed) {
    auto start_time = RealClock::now();

    // Each block is a list of keys and values, sorted by their UnsaltedHash. This unsalted hash
    // remains the same across all blocks, meaning the order remains the same. We can therefore
    // merge blocks using a merge-sort esque operator, in a single linear scan.
    //
    // Open each file.
    std::vector<FileReader> block_file_readers;
    for (const auto* block : blocks) {
      block_file_readers.emplace_back(block->random_access_file_reader->GetFilePath());
    }

    // Then open the output file.
    SnapshottableFile output_file(storage_database.GetDatabaseDirectory());

    // We merge sort by the unsalted hash followed by the key itself.
    struct SlotWithUnsaltedHash {
      Key key;
      Value value;
      ImmutableBlock::UnsaltedHash unsalted_hash;

      static SlotWithUnsaltedHash SlotFromInMemoryKeyValue(const Key& key, const Value& value) {
        SlotWithUnsaltedHash slot;
        slot.key = key;
        slot.value = value;
        // Then calculate the unsalted hash. The key's serialised format is just the in-memory byte
        // representation.
        slot.unsalted_hash = ImmutableBlock::UnsaltedHashKey(StaticTypeToByteSpan(slot.key));
        return slot;
      }

      static SlotWithUnsaltedHash ReadSlotFromFile(const ImmutableBlock& block,
                                                   FileReader& reader) {
        // Allocate space to read the serialised key and value from the block.
        static thread_local std::vector<std::uint8_t> serialised_key;
        static thread_local std::vector<std::uint8_t> serialised_value;
        serialised_key.resize(block.header.key_size_bytes);
        serialised_value.resize(block.header.value_size_bytes);

        // Read the data from the file, expecting to succeed.
        RELEASE_ASSERT(reader.ReadSizedData(serialised_key));
        RELEASE_ASSERT(reader.ReadSizedData(serialised_value));

        // The block must have the same key size as we have in memory, as the key is byte-wise
        // interpreted. Copy it into the slot.
        SlotWithUnsaltedHash slot;
        RELEASE_ASSERT(serialised_key.size() == sizeof(Key));
        static_assert(traits::IsDefinitelyTriviallyComparable<Key>);
        memcpy(&slot.key, serialised_key.data(), sizeof(Key));

        // The values are smash serialised, deserialise into our in-memory value.
        slot.value = smash::DeserialiseFromBufferChecked<Value>(serialised_value);

        // Then calculate the unsalted hash. The key's serialised format is just the in-memory byte
        // representation.
        slot.unsalted_hash = ImmutableBlock::UnsaltedHashKey(StaticTypeToByteSpan(slot.key));
        return slot;
      }

      bool operator<(const SlotWithUnsaltedHash& other) const {
        if (unsalted_hash == other.unsalted_hash) {
          return IceBytewiseOrderer<Key>{}(key, other.key);
        } else {
          return unsalted_hash < other.unsalted_hash;
        }
      }

    private:
      SlotWithUnsaltedHash() = default;
    };

    // Then sort the in-memory data by its unsalted hash.
    std::vector<SlotWithUnsaltedHash> in_memory_data_sorted;
    for (const auto& [key, value] : in_memory_data) {
      in_memory_data_sorted.emplace_back(
          SlotWithUnsaltedHash::SlotFromInMemoryKeyValue(key, value));
    }
    std::sort(in_memory_data_sorted.begin(), in_memory_data_sorted.end());

    // Then merge all blocks, along with the in-memory-data. The in-memory data is the first
    // "source", followed by the blocks in order.
    std::vector<Optional<SlotWithUnsaltedHash>> next_slots_per_source;
    next_slots_per_source.resize(blocks.size() + 1);
    std::vector<std::size_t> num_consumed_block_slots;
    num_consumed_block_slots.resize(blocks.size());
    std::size_t num_consumed_in_memory_slots = 0;
    std::size_t total_num_output_slots = 0;

    // Take the first slots for each source.
    auto take_new_slot = [&](std::size_t source_index) {
      if (source_index == 0) {
        // This source is the in memory data.
        if (num_consumed_in_memory_slots < in_memory_data_sorted.size()) {
          // We have another slot.
          next_slots_per_source[0] = in_memory_data_sorted[num_consumed_in_memory_slots];
          num_consumed_in_memory_slots++;
        } else {
          // We have ran out of slots.
          next_slots_per_source[0] = std::nullopt;
        }
      } else {
        // This source is a block.
        std::size_t block_index = source_index - 1;
        if (num_consumed_block_slots[block_index] < blocks[block_index]->NumElements()) {
          // We have another slot.
          next_slots_per_source[1 + block_index] = SlotWithUnsaltedHash::ReadSlotFromFile(
              *blocks[block_index], block_file_readers[block_index]);
          num_consumed_block_slots[block_index]++;
        } else {
          // We have ran out of slots.
          next_slots_per_source[1 + block_index] = std::nullopt;
        }
      }
    };
    for (std::size_t i = 0; i < next_slots_per_source.size(); i++) {
      take_new_slot(i);
    }

    // Then add all slots. We write into a buffered writer as this results in many small writes.
    BufferedSnapshottableFileWriter file_writer{output_file};
    while (true) {
      // Find the next lowest slot. If a key appears in multiple sources, next_source_index will
      // point to the first source that contains the key, which is source whos value we should pick.
      std::size_t next_source_index = 0;
      for (std::size_t i = 0; i < next_slots_per_source.size(); i++) {
        if (!next_slots_per_source[i]) {
          // This source does not have another slot.
          continue;
        }

        if (!next_slots_per_source[next_source_index] ||
            *next_slots_per_source[i] < *next_slots_per_source[next_source_index]) {
          next_source_index = i;
        }
      }

      if (!next_slots_per_source[next_source_index]) {
        // There are no more slots. Stop.
        break;
      }

      // Add the next slot. The key is written out with its in-memory format, and the value is smash
      // serialised. Note that all nodes must be using the exact same Smash property set, which is
      // why this new written block is deterministic.
      const SlotWithUnsaltedHash& next_slot = *next_slots_per_source[next_source_index];
      file_writer.Append(StaticTypeToByteSpan(next_slot.key));
      ByteSpanConst serialised_value = SerialiseValueBuffer(next_slot.value, versioned_parameters);

      file_writer.Append(serialised_value);
      total_num_output_slots++;

      // Refill any source who had this key, as we do not want to add duplicate keys.
      Key key_being_added = next_slots_per_source[next_source_index]->key;
      for (std::size_t i = 0; i < next_slots_per_source.size(); i++) {
        if (next_slots_per_source[i] && next_slots_per_source[i]->key == key_being_added) {
          // Refill this source.
          take_new_slot(i);
        }
      }
    }
    file_writer.Flush();

    // Then create the block.
    ImmutableBlock merged_block;
    merged_block.header.num_elements = total_num_output_slots;
    merged_block.header.key_size_bytes = sizeof(Key);

    // The value must have a fixed smash size, known ahead of time. We have reserialised all
    // values in the new block, according to the property set we have in-memory, which is why this
    // is consistent.
    IceEncoder<Value>::RunFunctionWithEncoder(
        versioned_parameters, [&merged_block]<typename Encoder>(const Encoder& encoder) {
          merged_block.header.value_size_bytes =
              encoder.template GetFixedEncodedSizeForType<Value>();
        });

    // Open the random access file.
    merged_block.random_access_file_reader = std::make_unique<RandomAccessFileReader>(
        output_file.GetFilePath(), parameters.local_parameters.use_direct_io);

    // Calculate a deterministic but unpredictable hash salt for this new block.
    merged_block.hash_salt = GeneratePseudoRandomLocalSalt(random_seed);
    static_assert(sizeof(merged_block.header.bloom_hash_salt_bytes) == sizeof(IceLocalSalt));
    memcpy(&merged_block.header.bloom_hash_salt_bytes, &merged_block.hash_salt,
           sizeof(IceLocalSalt));
    merged_block.header.bloom_bits_per_element =
        parameters.protocol_parameters.bloom_filter_bits_per_key;

    // Somnia used to zero pad the file with 512 bytes in order to allow direct I/O reads on the
    // file, and this zero padding was on the protocol enshrined file, so impacted the block hash.
    // We then needed to change the page size to 4KB, but this would result in different block
    // hashes. We therefore always zero pad by 512 bytes here, for backwards compatibility, but zero
    // pad the local file when loaded into an immutable block, effectively removing the page size as
    // a protocol enshrined value.
    std::vector<std::uint8_t> zero_padding;
    zero_padding.resize(512);
    output_file.Append(zero_padding);

    // And write the smash serialised header after the slots and the padding.
    ByteSpanConst serialised_header = smash::SerialiseToBuffer(merged_block.header);
    output_file.Append(serialised_header);

    // Followed by the size in bytes of the serialised header, using 4 bytes.
    output_file.AppendStaticType<std::uint32_t>(serialised_header.size());

    // Then snapshot the file.
    merged_block.block_hash = output_file.CreateSnapshot(storage_database);

    // Then append enough zeros to the local file for the direct I/O reads to succeed. See comment
    // above as to why this is done after the snapshot is taken.
    zero_padding.resize(RandomAccessFileReader::kDirectModePageSize);
    output_file.Append(zero_padding);

    // And make sure it is synchronised to disk, as we are using direct I/O.
    output_file.SynchroniseToDisk();

    // And build the merged indices.
    merged_block.BuildInMemoryIndices(versioned_parameters);

    spdlog::info("Created merged block at {} with {} elements in {} milliseconds.",
                 merged_block.random_access_file_reader->GetFilePath(),
                 merged_block.header.num_elements,
                 DurationToUnixMillis(RealClock::now() - start_time));

#ifndef NDEBUG
    UnorderedMap<std::string, std::string> values_in_file;
    merged_block.ForEachFullSlot([&](const auto& slot) {
      RELEASE_ASSERT(!values_in_file.count(BytesToString(slot.key)));
      values_in_file.emplace(BytesToString(slot.key), BytesToString(slot.value));
    });

    UnorderedMap<std::string, std::string> values_expected_in_file;
    for (const auto& [key, value] : in_memory_data) {
      // Serialise the key and value.
      ByteSpanConst serialised_key = StaticTypeToByteSpan(key);
      ByteSpanConst serialised_value = SerialiseValueBuffer(value, versioned_parameters);
      values_expected_in_file.emplace(BytesToString(serialised_key),
                                      BytesToString(serialised_value));
    }
    for (const auto* block : blocks) {
      block->ForEachFullSlot([&](const auto& slot) {
        values_expected_in_file.emplace(BytesToString(slot.key), BytesToString(slot.value));
      });
    }
    RELEASE_ASSERT(values_in_file == values_expected_in_file);
#endif

    return merged_block;
  }

private:
  FORCE_INLINE static ByteSpanConst
  SerialiseValueBuffer(const Value& value, const IceVersionedParameters& versioned_parameters) {
    ByteSpanConst serialised_value = IceEncoder<Value>::RunFunctionWithEncoder(
        versioned_parameters, [&]<typename Encoder>(Encoder& encoder) {
          encoder.Reset();
          encoder.Write(value);

          // This must always have a consistent size, which is always known ahead of time.
          RELEASE_ASSERT(encoder.GetBuffer().size() ==
                         encoder.template GetFixedEncodedSizeForType<Value>());

          return encoder.GetBuffer();
        });

    return serialised_value;
  }
};

}  // namespace somnia::ice::internal