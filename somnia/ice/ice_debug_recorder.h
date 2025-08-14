#pragma once

#include "somnia/ice/ice_background_worker.h"
#include "somnia/ice/ice_database_state.h"
#include "somnia/ice/immutable_block.h"
#include "somnia/ice/immutable_block_merger.h"
#include "somnia/ice/lru_cache.h"
#include "somnia/ice/parameters.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/lib/metrics.h"
#include "somnia/storage/storage_database.h"

#ifndef NDEBUG
#define ENABLE_ICE_DEBUG_RECORDER 1
#else
#define ENABLE_ICE_DEBUG_RECORDER 0
#endif

namespace somnia::ice {

#if ENABLE_ICE_DEBUG_RECORDER
struct IceDebugRecorder {
  IceDebugRecorder(const IceParameters& parameters,
                   const IceReferenceIterationId& reference_iteration_id)
  : parameters{parameters}, reference_iteration_id{reference_iteration_id} {
    if (parameters.local_parameters.enable_debug_recorder &&
        parameters.local_parameters.write_debug_recorder_to_file) {
      std::string file_name = "/tmp/somnia_ice_debug_recorder_" + parameters.local_parameters.name +
          "_" + std::to_string(RandomInteger<std::uint64_t>()) + ".txt";
      spdlog::info("Writing IceDebugRecorder for {} to {}", parameters.local_parameters.name,
                   file_name);
      file_stream = std::ofstream(file_name);
      RELEASE_ASSERT(file_stream->is_open());
    }
    if (parameters.local_parameters.enable_debug_recorder &&
        parameters.local_parameters.debug_recorder_in_memory_database) {
      spdlog::info("Writing IceDebugRecorder for {} into in memory database.",
                   parameters.local_parameters.name);
    }
  }

  ~IceDebugRecorder() {
    if (file_stream) {
      file_stream->close();
    }
  }

  bool IsEnabled() const {
    return parameters.local_parameters.enable_debug_recorder;
  }

  IceDebugRecorderSnapshot TakeSnapshot() {
    if (file_stream) {
      *file_stream << "Taking snapshot next_operation_index: " << next_operation_index
                   << " current_hash: " << HashToHexString(current_hash) << std::endl;
    }
    IceDebugRecorderSnapshot snapshot;
    snapshot.next_operation_index = next_operation_index;
    snapshot.current_hash = current_hash;
    return snapshot;
  }

  void LoadSnapshot(const IceDebugRecorderSnapshot& snapshot) {
    next_operation_index = snapshot.next_operation_index;
    current_hash = snapshot.current_hash;

    if (file_stream) {
      *file_stream << "Loaded snapshot next_operation_index: " << next_operation_index
                   << " current_hash: " << HashToHexString(current_hash) << std::endl;
    }
  }

  template <typename... Args>
  void AddOperation(const char* name, const Args&... args) {
    if (!parameters.local_parameters.enable_debug_recorder) {
      return;
    }

    // Assign an operation index.
    std::uint64_t operation_index = next_operation_index++;

    static thread_local smash::SmashEncoder writer;
    writer.Reset();
    // Add the operation name.
    writer.Write(ByteSpanConst{reinterpret_cast<const std::uint8_t*>(name), strlen(name)});
    // Add each argument.
    AddArguments(writer, args...);

    // Hash the operation.
    Hash operation_hash = BLAKE3::HashData(writer.GetBuffer());

    // Update the current hash.
    current_hash = smash::HashCombine(current_hash, operation_hash);

    // Write to the output file.
    WriteOperationToFile(operation_index, name, writer.GetBuffer(), args...);

    // Write to the in memory database.
    WriteOperationToInMemoryDatabase(operation_index, name, writer.GetBuffer());
  }

  static void ResetInMemoryDatabase() {
    std::lock_guard guard{in_memory_database->lock};
    in_memory_database->operations_per_database.clear();
  }

private:
  struct InMemoryDatabase {
    std::mutex lock;
    UnorderedMap<std::string, UnorderedMap<std::uint64_t, Hash>> operations_per_database;
  };
  inline static std::unique_ptr<InMemoryDatabase> in_memory_database =
      std::make_unique<InMemoryDatabase>();

  IceParameters parameters;
  const IceReferenceIterationId& reference_iteration_id;
  std::uint64_t next_operation_index = 0;
  Hash current_hash = ZeroHash();
  Optional<std::ofstream> file_stream;

  template <typename... Args>
  void WriteOperationToFile(std::uint64_t op_index, const char* name, ByteSpanConst operation,
                            const Args&... args) {
    if (file_stream) {
      *file_stream << op_index << " " << name << " " << HashToHexString(current_hash) << " "
                   << BytesToHex(operation) << " ref: " << reference_iteration_id << " args: ";
      (([&](const auto& argument) constexpr {
         if constexpr (traits::IsFormattable<decltype(argument)>) {
           *file_stream << fmt::format("{} ", argument);
         } else {
           static thread_local smash::SmashEncoder encoder;
           encoder.Reset();
           AddArgument(encoder, argument);
           *file_stream << fmt::format("{} ", encoder.GetBuffer());
         }
       }(args)),
       ...);
      *file_stream << std::endl;
    }
  }

  void WriteOperationToInMemoryDatabase(std::uint64_t op_index, const char* name,
                                        ByteSpanConst operation) {
    if (!parameters.local_parameters.debug_recorder_in_memory_database) {
      return;
    }

    std::lock_guard guard{in_memory_database->lock};
    auto& operations =
        in_memory_database->operations_per_database[parameters.local_parameters.name];
    if (!operations.count(op_index)) {
      // This is the first database to reach this operation.
      operations.emplace(op_index, current_hash);
    } else {
      // Make sure this matches the same hash.
      const Hash& expected_hash = operations.at(op_index);
      if (expected_hash != current_hash) {
        spdlog::fatal("Mismatched operation hash on {} at index {} operation {}. Args {}",
                      parameters.local_parameters.name, op_index, name, BytesToHex(operation));
      }
    }
  }

  template <typename T>
  void AddArgument(smash::SmashEncoder& writer, const T& value) {
    if constexpr (traits::IsDefinitelyTriviallyComparable<T>) {
      std::array<std::uint8_t, sizeof(T)> data;
      memcpy(&data, &value, sizeof(value));
      writer.Write(data);
    } else {
      writer.Write(value);
    }
  }

  template <typename FirstArg, typename... Args>
  void AddArguments(smash::SmashEncoder& writer, const FirstArg& first_arg,
                    const Args&... remaining_args) {
    AddArgument(writer, first_arg);
    AddArguments<Args...>(writer, remaining_args...);
  }

  template <typename FirstArg>
  void AddArguments(smash::SmashEncoder& writer, const FirstArg& first_arg) {
    AddArgument(writer, first_arg);
  }

  void AddArguments(smash::SmashEncoder&) {}
};

#else
struct IceDebugRecorder {
  IceDebugRecorder(const IceParameters& parameters,
                   const IceReferenceIterationId& reference_iteration_id) {
    spdlog::debug("The IceDebugRecorder is compiled out in this build.");
  }

  FORCE_INLINE bool IsEnabled() {
    return false;
  }

  FORCE_INLINE IceDebugRecorderSnapshot TakeSnapshot() {
    IceDebugRecorderSnapshot snapshot;
    snapshot.next_operation_index = 0;
    snapshot.current_hash = ZeroHash();
    return snapshot;
  }

  FORCE_INLINE void LoadSnapshot(const IceDebugRecorderSnapshot& snapshot) {
    // We cannot load a snapshot from a build that used the debug recorder.
    RELEASE_ASSERT(snapshot.next_operation_index == 0);
    RELEASE_ASSERT(snapshot.current_hash == ZeroHash());
  }

  static void ResetInMemoryDatabase() {}

  template <typename... Args>
  FORCE_INLINE void AddOperation(const char*, const Args&...) {}
};
#endif

}  // namespace somnia::ice