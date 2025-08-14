#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/mmap_buffer.h"
#include "somnia/prism/prism_assembler_common.h"
#include "somnia/prism/prism_assembler_engine.h"
#include "somnia/prism/prism_program_storage.h"
#include "somnia/prism/prism_static_analyzer.h"
#include "somnia/prism/prism_virtual_stack.h"
#include <cstdint>
#include <memory>

namespace somnia::prism::assembler {

struct PrismAssembler {
  PrismAssembler(const StaticallyAnalysedProgram& analysed_program,
                 const PrismParameters& prism_parameters)
  : analysed_program{analysed_program}, prism_parameters{prism_parameters} {
    code.init(rt.environment(), rt.cpuFeatures());
    data_code.init(rt.environment(), rt.cpuFeatures());
  }

  Optional<PrismProgramHandle> AssembleProgram(PrismProgramStorage& program_storage) {
    RELEASE_ASSERT(code.textSection()->bufferSize() == 0);
    RELEASE_ASSERT(data_code.textSection()->bufferSize() == 0);

    auto start_time = MonotonicClock::now();

    AssemblerEngine engine{analysed_program.GetAnalysedBlocks(), code, data_code, prism_parameters};

    PrismProgram::Dependencies assembled_program_dependencies = engine.Run();

    std::size_t aligned_code_size = (code.textSection()->bufferSize() | 31) + 1;
    std::size_t aligned_data_size = (data_code.textSection()->bufferSize() | 31) + 1;

    code_storage.resize(aligned_code_size + aligned_data_size);

    PotentiallyZeroMemcpy(code_storage.data(), code.textSection()->buffer().data(),
                          code.textSection()->bufferSize());
    PotentiallyZeroMemcpy(code_storage.data() + aligned_code_size, data_code.textSection()->data(),
                          data_code.textSection()->bufferSize());

    code.reset();
    data_code.reset();

    auto end_time = MonotonicClock::now();
    spdlog::info("Compilation finished in {} seconds.",
                 std::chrono::duration<double>(end_time - start_time).count());

    return program_storage.AddProgram(
        PrismProgram{code_storage, std::move(assembled_program_dependencies)});
  }

  const StaticallyAnalysedProgram& analysed_program;
  PrismParameters prism_parameters;
  JitRuntime rt;
  CodeHolder code;
  CodeHolder data_code;
  std::vector<std::uint8_t> code_storage;
};

}  // namespace somnia::prism::assembler
