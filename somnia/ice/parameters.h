#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"

namespace somnia::ice {

// These parameters can be changed at runtime, and reflect ice parameters pertaining to hard forks.
struct IceVersionedParameters {
  bool enable_async_file_reader_fix = true;
  bool dynamic_first_level_size = false;
  std::uint64_t num_elements_to_merge_per_second = 100'000;
  bool enable_predictable_cache_miss_gas = true;
  std::uint64_t ice_value_smash_version = 0;

  bool operator==(const IceVersionedParameters&) const = default;
  bool operator!=(const IceVersionedParameters&) const = default;
};

struct IceProtocolParameters {
  HELP("The size of the immutable block bloom filter")
  std::uint64_t bloom_filter_bits_per_key = 15;

  // This is the value used for the first level size before we moved to a dynamic size (as a
  // percentage of the cache size).
  std::uint64_t first_level_size_before_dynamic = 256 * 1024;

  HELP("The first immutable block level size will be the cache size divided by this number.")
  std::uint64_t first_level_size_divisor = 16;

  HELP(
      "The number of elements in the ice in-memory cache. This can be changed if a snapshot is "
      "loaded with a different cache size.")
  std::uint64_t initial_in_memory_cache_size_elements = 8 * 1024;

  static IceProtocolParameters
  IceProtocolParametersWithNumInMemoryElements(std::uint64_t num_in_memory_elements) {
    IceProtocolParameters parameters;
    parameters.initial_in_memory_cache_size_elements = num_in_memory_elements;
    return parameters;
  }
};

struct IceLocalParameters {
  HELP("The name of the ice database")
  std::string name;

  HELP("Whether to enable the ice debug recorder")
  bool enable_debug_recorder = false;

  HELP("Whether the ice debug recorder should use the in-memory database")
  bool debug_recorder_in_memory_database = true;

  HELP("Whether the ice debug recorder should write the log to a file")
  bool write_debug_recorder_to_file = false;

  HELP(
      "Whether Ice should save its snapshots into the storage database, or just return the "
      "snapshot hash without doing so. Used for testing only.")
  bool save_snapshots_to_storage_database = true;

  HELP("The number of elements in the local immutable block cache")
  std::uint64_t local_immutable_block_cache_size_elements = 2 * 1024;

  HELP("The snapshot pumping will not write more than this rate of bytes into the storage database")
  std::uint64_t target_maximum_cycles_per_snapshot_pump =
      DurationToApproximateCycles(std::chrono::milliseconds(1));

  static IceLocalParameters IceLocalParametersWithName(const std::string& name) {
    IceLocalParameters parameters;

    parameters.name = name;
    return parameters;
  }
  HELP(
      "If true, the slot positions of each key inserted into the cache at any point will be "
      "indexed whenever a snapshot is taken.")
  bool index_cache_slot_positions = false;

  HELP("Merged immutable blocks will remain loaded for this amount of time.")
  RealClock::duration old_immutable_block_time_to_live = std::chrono::days(1);

  HELP("Whether Ice should use direct I/O for immutable block reads.")
  bool use_direct_io = true;
};

struct IceParameters {
  // These must be agreed by all nodes in the network.
  IceProtocolParameters protocol_parameters;

  // These can be locally changed without requiring all nodes to agree.
  IceLocalParameters local_parameters;
};

}  // namespace somnia::ice