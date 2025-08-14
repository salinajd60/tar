#pragma once

#include "somnia/lib/common.h"

namespace somnia::prism {

struct ClangCompiler {
  static bool CompileCpp(const std::string& program_code, const std::string& library_file);

private:
  static void WriteStubFile(const std::string& program_header, const std::string& output_file);
  static std::string UnpackAndGetHeadersDirectory();
};

}  // namespace somnia::prism