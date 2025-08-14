#pragma once

#include "somnia/execution/evm_execution_environment.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/mmap_buffer.h"
#include "somnia/prism/prism_program.h"
#include "somnia/prism/program_loader.h"

namespace somnia::prism {
inline GaugeMetric<std::uint64_t> kPrismProgramStorageRemainingCapacity{
    "prism_program_storage_remaining_capacity"};

struct PrismProgramHandle {
  std::size_t offset;
  std::size_t size;
  std::uint64_t epoch;
};

struct PrismProgramStorage {
  PrismProgramStorage(const ChainParameters& chain_parameters)
  : max_storage_capacity{
        chain_parameters.local_parameters.prism_parameters.max_compiled_program_storage_capacity} {
    // Allocate memory for compiled programs.
    code_storage = Span<uint8_t>(allocator.allocate(max_storage_capacity), max_storage_capacity);
    RELEASE_ASSERT(code_storage.data() != nullptr);

    // And set the memory region to be executable, which must succeed.
    bool success = SetStorageMemoryProtection(MMAPProtection::kExecutable);
    RELEASE_ASSERT(success);

    kPrismProgramStorageRemainingCapacity.Set(GetRemainingCapacity());
  }

  ~PrismProgramStorage() {
    allocator.deallocate(code_storage.data(), code_storage.size());
  }

  Optional<PrismProgramHandle> AddProgram(PrismProgram&& new_program) {
    // Align the program size to 32 bytes.
    std::size_t aligned_program_size = (new_program.code.size() | 31) + 1;

    if (max_storage_capacity - next_available_slot < aligned_program_size) {
      // Not enough storage to store compiled program. Fail the compilation.
      return std::nullopt;
    }

    // Try making the storage allocation writeable.
    bool set_writable_success = SetStorageMemoryProtection(MMAPProtection::kWritable);
    if (!set_writable_success) {
      spdlog::error(
          "Failed to set PrismProgramStorage allocation to writable. Failing compilation.");
      RELEASE_ASSERT(false && "This is not expected to fail");
      return std::nullopt;
    }

    // Copy the assembled program code and its dependencies to the storage.
    PrismProgramHandle new_program_handle{next_available_slot, aligned_program_size, epoch};
    memcpy(&code_storage[next_available_slot], new_program.code.data(), new_program.code.size());
    next_available_slot += aligned_program_size;
    RELEASE_ASSERT(next_available_slot % 32 == 0);
    dependency_storage.emplace_back(std::move(new_program.dependencies));

    // And make the storage allocation executable again.
    bool set_executable_success = SetStorageMemoryProtection(MMAPProtection::kExecutable);
    if (!set_executable_success) {
      spdlog::error(
          "Failed to set PrismProgramStorage allocation to executable. Resetting the storage to "
          "prevent execution of existing compiled programs.");
      RELEASE_ASSERT(false && "This is not expected to fail");
      Clear();
      return std::nullopt;
    }

    kPrismProgramStorageRemainingCapacity.Set(GetRemainingCapacity());

    return new_program_handle;
  }

  Optional<void*> LoadProgram(const PrismProgramHandle& program_handle) const {
    if (program_handle.epoch < epoch) {
      return std::nullopt;
    }

    return &code_storage[program_handle.offset];
  }

  void Clear() {
    // Reset the next available slot cursor and advance the storage epoch. This will invalidate
    // existing prorgam handles.
    next_available_slot = 0;
    epoch++;
    // And destruct existing dependencies, as we won't be using them anymore.
    dependency_storage.clear();

    kPrismProgramStorageRemainingCapacity.Set(GetRemainingCapacity());
  }

  std::size_t GetRemainingCapacity() const {
    return max_storage_capacity - next_available_slot;
  }

private:
  bool SetStorageMemoryProtection(MMAPProtection protection) {
    return allocator.set_protection(code_storage.data(), code_storage.size(), protection);
  }

  std::size_t max_storage_capacity;
  // Prism programs must be 32-byte alligned to allow AVX 256 instructions.
  MMAPAllocator<uint8_t, 32> allocator;

  ByteSpan code_storage;
  std::vector<PrismProgram::Dependencies> dependency_storage;

  std::size_t next_available_slot = 0;
  std::size_t epoch = 0;
};

struct NativeLoadedProgram : public LoadedProgramInterface {
  explicit NativeLoadedProgram(const PrismProgramStorage& program_storage,
                               PrismProgramHandle program_handle)
  : program_storage{program_storage}, program_handle{std::move(program_handle)} {}
  typedef EvmCallFrameResult (*RunProgramFunc)(EvmExecutionEnvironment& execution_environment,
                                               VirtualStack::Cursor stack);

  typedef EvmCallFrameResult (*RunProgramFuncWithTracer)(
      EvmExecutionEnvironment& execution_environment, VirtualStack::Cursor stack,
      ExecutionTracer& execution_tracer);

  virtual ~NativeLoadedProgram() = default;

  virtual EvmCallFrameResult RunProgram(EvmExecutionEnvironment& execution_environment,
                                        LoadedProgramParameters& parameters) override {
    RELEASE_ASSERT(IsAvailable());
    // Load the program from storage.
    auto run_program_func =
        reinterpret_cast<RunProgramFunc>(*program_storage.LoadProgram(program_handle));

    // Native prism programs only operate on the virtual stack.
    VirtualStack::Cursor cursor = parameters.virtual_stack.Reset().cursor;
    auto result = run_program_func(execution_environment, cursor);
    return result;
  }

  virtual EvmCallFrameResult RunProgramWithTracer(EvmExecutionEnvironment& execution_environment,
                                                  LoadedProgramParameters& parameters,
                                                  ExecutionTracer& execution_tracer) override {
    RELEASE_ASSERT(IsAvailable());
    // Load the program from storage.
    auto run_program_func =
        reinterpret_cast<RunProgramFuncWithTracer>(*program_storage.LoadProgram(program_handle));

    // Native prism programs only operate on the virtual stack.
    VirtualStack::Cursor cursor = parameters.virtual_stack.Reset().cursor;
    auto result = run_program_func(execution_environment, cursor, execution_tracer);
    return result;
  }

  virtual bool IsAvailable() override {
    return program_storage.LoadProgram(program_handle).has_value();
  }

private:
  const PrismProgramStorage& program_storage;
  PrismProgramHandle program_handle;
};

};  // namespace somnia::prism