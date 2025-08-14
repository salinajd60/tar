#pragma once

#include "common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/result.h"

namespace somnia {

struct RandomAccessFileReader {
  // 4KB is the default page size used in RocksDB. See:
  // https://github.com/facebook/rocksdb/blob/947a63400f201e49d16bde3af4c89a996f49c3f0/include/rocksdb/env.h#L73
  static constexpr std::size_t kDirectModePageSize = 4 * 1024;

  // A helpful type alias to allow calls to `Read` in direct mode.
  using AlignedVector =
      std::vector<std::uint8_t, AlignedAllocator<std::uint8_t, kDirectModePageSize>>;

  explicit RandomAccessFileReader(const std::string& file_path, bool direct_mode = false);

  ONLY_MOVABLE(RandomAccessFileReader);

  // This will return an error if the read goes past the end of the file. It will crash under any
  // other IO error.
  //
  // If the file was opened with `direct_mode`, the byte offset, `output.data()` and `output.size()`
  // must be aligned to `kDirectModePageSize`.
  Result<void> Read(std::size_t byte_offset, ByteSpan output);
  const std::string& GetFilePath() const;

private:
  struct FileDescriptorDeletor {
    void operator()(int* file_descriptor) const;
  };

  std::string file_path;
  bool direct_mode;
  // This is the Linux file descriptor for the opened file.
  std::unique_ptr<int, FileDescriptorDeletor> file_descriptor;
};

}  // namespace somnia