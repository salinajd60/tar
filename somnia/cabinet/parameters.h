#pragma once

#include <cstddef>
#include <filesystem>
#include <string>

namespace somnia::cabinet {
struct CabinetParameters {
  std::size_t max_in_memory_cache_size = 1ull * 1024 * 1024 * 1024;
  bool save_snapshot_to_storage_database = true;
};
}  // namespace somnia::cabinet