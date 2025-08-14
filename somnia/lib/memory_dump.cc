#include "somnia/lib/memory_dump.h"

#include "absl/debugging/stacktrace.h"
#include "somnia/lib/logging.h"
#include "tcmalloc/malloc_extension.h"
#include <backward.hpp>

namespace somnia {

// This will find a function name given a code address, and will cache the resolutions, as well as
// using `dladdr` where possible.
struct FunctionNameResolver {
  std::string ResolveFunctionName(void* address) {
    if (!resolved_cache.contains(address)) {
      resolved_cache.emplace(address, ResolveFunctionNameUncached(address));
    }

    return resolved_cache.at(address);
  }

private:
  UnorderedMap<void*, std::string> resolved_cache;
  backward::TraceResolver trace_resolver;

  std::string ResolveFunctionNameUncached(void* address) {
    // Then try and use dladdr directly, which is very fast when it can load the symbol.
    Dl_info dl_info;
    if (dladdr(address, &dl_info) && dl_info.dli_sname) {
      // Loading the symbol worked, try and demangle it.
      int status;
      char* demangled = abi::__cxa_demangle(dl_info.dli_sname, nullptr, nullptr, &status);
      if (status == 0 && demangled) {
        // The name could be demangled. Return it.
        std::string result{demangled};
        std::free(demangled);
        return result;
      } else {
        // Otherwise the name could not be demangled, return the mangled or C name.
        return dl_info.dli_sname;
      }
    }

    // Resolving with dladdr failed. Fall back to backwards.hpp which uses BFD. This is slow but
    // captures more cases.
    backward::Trace trace{address, 0};
    backward::ResolvedTrace resolved_trace = trace_resolver.resolve(trace);
    return resolved_trace.object_function;
  }
};

void DumpMemorySnapshot(const std::string& output_file_name) {
  spdlog::info("Dumping memory snapshot to {}", output_file_name);

  // Take a snapshot.
  auto profile = tcmalloc::MallocExtension::SnapshotCurrent(tcmalloc::ProfileType::kHeap);

  // Then open the output file.
  FileWriter output_file{output_file_name};

  // Create a function name resolver, which gives us the function names given a code address.
  FunctionNameResolver function_name_resolver;

  // Then go through each sample, evaluating the stack trace and writing out in the flamegraph
  // format.
  UnorderedMap<std::string, std::uint64_t> counts_per_thread;
  profile.Iterate([&](const tcmalloc::Profile::Sample& sample) {
    // Build the stack-collapsed format, starting with the thread name.
    std::string stack_line = std::string{sample.thread_name};

    // Resolve each stack frame, in reverse order.
    for (std::int64_t i = sample.depth; i >= 0; i--) {
      std::string function_name = function_name_resolver.ResolveFunctionName(sample.stack[i]);

      if (function_name.empty()) {
        // The function name is empty, skip it.
        continue;
      }

      if (StringContains(function_name, "tcmalloc_internal")) {
        // All sample allocations include the actual sampling functions inside of TCMalloc, so we
        // skip these.
        continue;
      }

      stack_line += ";" + function_name;
    }

    // And add the byte count.
    stack_line += fmt::format(" {}\n", sample.sum);

    // Then write to the file.
    output_file.AddData(StringViewToByteSpan(stack_line));
  });

  output_file.Close();
  spdlog::info(
      "Written memory dump to {}. Generate flamegraph with `flamegraph.pl --countname bytes {} > "
      "dump.svg`",
      output_file_name, output_file_name);
}

}  // namespace somnia