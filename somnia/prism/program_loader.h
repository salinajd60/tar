#pragma once

#include "somnia/execution/evm_common.h"
#include "somnia/execution/evm_execution_environment.h"
#include "somnia/execution/evm_tracing.h"
#include "somnia/prism/prism_stack.h"
#include "somnia/prism/prism_virtual_stack.h"
#include <dlfcn.h>

namespace somnia::prism {

struct LoadedProgramParameters {
  Stack stack;
  VirtualStack virtual_stack;
};

struct LoadedProgramInterface {
  virtual EvmCallFrameResult RunProgram(EvmExecutionEnvironment& execution_environment,
                                        LoadedProgramParameters& parameters) = 0;
  virtual EvmCallFrameResult RunProgramWithTracer(EvmExecutionEnvironment& execution_environment,
                                                  LoadedProgramParameters& parameters,
                                                  ExecutionTracer& execution_tracer) = 0;
  virtual ~LoadedProgramInterface() = default;
  virtual bool IsAvailable() = 0;
};

// The DynamicLoadedProgram
struct DynamicLoadedProgram : public LoadedProgramInterface {
  typedef EvmCallFrameResult (*RunProgramFunc)(EvmExecutionEnvironment& execution_environment,
                                               Stack& stack);

  explicit DynamicLoadedProgram(const std::string& program_library_path) {
    library_ptr = dlopen(program_library_path.c_str(), RTLD_NOW);
    if (!library_ptr) {
      spdlog::error("Loading Prism program from {} failed: {}", program_library_path, dlerror());
      RELEASE_ASSERT(library_ptr != nullptr);
    }
    run_program_func = reinterpret_cast<RunProgramFunc>(dlsym(library_ptr, "RunProgram"));
  }

  virtual ~DynamicLoadedProgram() {
    RELEASE_ASSERT(library_ptr != nullptr);
    dlclose(library_ptr);
  }

  // Prevent copying and moving.
  NON_COPYABLE_OR_MOVABLE(DynamicLoadedProgram);

  virtual EvmCallFrameResult RunProgram(EvmExecutionEnvironment& execution_environment,
                                        LoadedProgramParameters& parameters) override {
    // Clang prism programs only operate on the non-virtual stack.
    // The stack will be reset by the program function.
    return run_program_func(execution_environment, parameters.stack);
  }

  virtual EvmCallFrameResult RunProgramWithTracer(EvmExecutionEnvironment& execution_environment,
                                                  LoadedProgramParameters& parameters,
                                                  ExecutionTracer& execution_tracer) override {
    // TODO: Implement execution tracer with clang compiled programs.
    spdlog::warn(
        "Clang loaded programs are not yet integrated with the ExecutionTracer. Running program "
        "without tracer.");
    return run_program_func(execution_environment, parameters.stack);
  }

  virtual bool IsAvailable() override {
    return true;
  }

private:
  void* library_ptr = nullptr;
  RunProgramFunc run_program_func = nullptr;
};

}  // namespace somnia::prism