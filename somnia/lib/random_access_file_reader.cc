#include "somnia/lib/random_access_file_reader.h"
#include "somnia/lib/logging.h"
#include <fcntl.h>
#include <unistd.h>

namespace somnia {

RandomAccessFileReader::RandomAccessFileReader(const std::string& file_path, bool direct_mode)
: file_path{file_path}, direct_mode{direct_mode} {
  // Open this file in read-only mode.
  int flags = O_RDONLY;
  if (direct_mode) {
    flags |= O_DIRECT;
  }
  file_descriptor = std::unique_ptr<int, FileDescriptorDeletor>(
      new int(open(file_path.c_str(), flags, S_IRUSR | S_IWUSR)));
  if (*file_descriptor < 0) {
    spdlog::error("Error opening RandomAccessFileReader file {}: {}", file_path, strerror(errno));
    RELEASE_ASSERT(false);
  }
}

Result<void> RandomAccessFileReader::Read(std::size_t byte_offset, ByteSpan output) {
  if (direct_mode) {
    // Ensure that the arguments are aligned correctly.
    RELEASE_ASSERT(byte_offset % kDirectModePageSize == 0);
    RELEASE_ASSERT(reinterpret_cast<std::intptr_t>(output.data()) % kDirectModePageSize == 0);
    RELEASE_ASSERT(output.size() % kDirectModePageSize == 0);
  }

  // Read from the file using pread.
  std::uint64_t total_bytes_read = 0;
  while (total_bytes_read < output.size()) {
    auto bytes_read = pread(*file_descriptor, output.data() + total_bytes_read,
                            output.size() - total_bytes_read, byte_offset + total_bytes_read);
    if (bytes_read == 0) {
      // A return value of 0 indicates the read is past the end of the file.
      return ResultError{};
    } else if (bytes_read == -1) {
      spdlog::critical("Failed to read from RandomAccessFileReader {}: {}", file_path,
                       strerror(errno));
      RELEASE_ASSERT(false);
    }
    total_bytes_read += bytes_read;
  }

  return ResultOk{};
}

const std::string& RandomAccessFileReader::GetFilePath() const {
  return file_path;
}

void RandomAccessFileReader::FileDescriptorDeletor::operator()(int* file_descriptor) const {
  // Close the file.
  int result = close(*file_descriptor);
  if (result == -1) {
    spdlog::error("Error closing RandomAccessFileReader: {}", strerror(errno));
    RELEASE_ASSERT(false);
  }

  // Delete the descriptor.
  delete file_descriptor;
}

}  // namespace somnia