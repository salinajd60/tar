#pragma once

#include "somnia/lib/common.h"

namespace somnia {

// Calling this will dump a file into `output_file_name` containing the resolved stacks of all
// TCMalloc sampled allocations, along with their allocated sizes. This file can then be fed
// directly into Brendan Gregg's flamegraph.pl script to get a flamegraph of the allocation samples.
//
// This will only output samples if TCMalloc is enabled (which is the case in our release builds).
// It uses TCMalloc's built in sampling, so does not require any extra setup on a build. This
// therefore works in our release builds (and is exposed via the `somnia_dumpMemory` RPC).
//
// For example:
//
// call DumpMemorySnapshot("/tmp/dump.txt")
// $ git clone https://github.com/brendangregg/FlameGraph
// $ cd FlameGraph
// $ ./flamegraph.pl --countname bytes /tmp/dump.txt > dump.svg
//
void DumpMemorySnapshot(const std::string& output_file_name);

}  // namespace somnia