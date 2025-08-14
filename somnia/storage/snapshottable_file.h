#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/storage/storage_database.h"
#include <vector>

namespace somnia {

// A `SnapshottableFile` is a file on disk, which can:
//
// * Be read from an offset.
// * Be appended to.
// * Have a cryptographic snapshot taken, where the data is also placed into a StorageDatabase.
// * Have those snapshots loaded from a StorageDatabase, where the on-disk file will be locally
//   recreated.
// * Expose the local file path which was created, for other systems to read (e.g. Ice using direct
//   I/O).
//
// The file is left in temporary storage once the SnapshottableFile object is destroyed (at the path
// returned by `GetFilePath`).
//
// The snapshot is created from the combined hashes of each "chunk" of the file, where a chunk is
// `kChunkSizeBytes` bytes. This ensures that each StorageDatabase entry is not too large, so:
// * The snapshot can be efficiently downloaded and stored using RocksDB.
// * Nodes only need to write recently appended data into the storage database when taking
//   snapshots.
// * Nodes only need to download incremental data when they reload a newer snapshot.
//
struct SnapshottableFile {
  // We split the file into 32 MB chunks, hashing each chunk independently.
  static constexpr std::size_t kChunkSizeBytes = 32ull * 1024 * 1024;

  SnapshottableFile(const std::string& storage_database_directory);
  ~SnapshottableFile();

  NON_COPYABLE_OR_MOVABLE(SnapshottableFile)

  // Reads data from the file.
  void Read(std::uint64_t byte_offset, Span<std::uint8_t> output) const;
  // Appends data to the end of the file.
  void Append(ByteSpanConst data);
  // This will remove all file data.
  void Clear();
  // This will call fsync, after which the appended contents is guaranteed to be written to disk.
  void SynchroniseToDisk();
  // This returns a cryptographic commitment to this file, and saves the file into the storage
  // database if it is given.
  Hash CreateSnapshot(Optional<StorageDatabase&> storage_database);
  static bool EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot,
                                    std::vector<Hash>& accessed_snapshot_blobs,
                                    StorageKeyType storage_key_type, bool disable_peer_requesting);
  // `EnsureDataForSnapshot` must be true for this snapshot.
  void LoadSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash);
  // These methods can be used to read from a snapshot of a file without loading the full file. They
  // return an error if the required data is missing or pruned from the storage database.
  static Result<std::uint64_t> GetFileSizeOfSnapshot(StorageDatabase& storage_database,
                                                     const Hash& snapshot_hash);
  static Result<std::vector<std::uint8_t>> ReadDataFromSnapshot(StorageDatabase& storage_database,
                                                                const Hash& snapshot_hash,
                                                                std::uint64_t byte_offset,
                                                                std::uint64_t num_bytes);

  // This gets the path to the underlying file, but the caller must never modify the file, only read
  // it.
  const std::string& GetFilePath() const {
    return file_path;
  }

  std::size_t SizeBytes() const {
    return file_size;
  }

  template <typename T>
  void AppendStaticType(const T& value) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    Append(ByteSpanConst(reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)));
  }

private:
  std::string file_path;
  // This is the Linux file descriptor for the on-disk representation of this file.
  int file_descriptor = -1;
  // This is the size of the file (including size on disk).
  std::uint64_t file_size = 0;
  // These are the BLAKE3 hashes of each _full_ chunk in the file, at the point of the last
  // snapshot.
  std::vector<Hash> full_file_chunks;

  void WriteToFile(ByteSpanConst data, std::uint64_t file_offset);
};

// A `BufferedSnapshottableFileWriter` can be used to incrementally write into a `SnapshottableFile`
// with small writes. It is undefined to read or write from the underlying SnapshottableFile while
// this writer has unflushed data.
struct BufferedSnapshottableFileWriter {
  BufferedSnapshottableFileWriter(SnapshottableFile& file) : file{file} {}
  ~BufferedSnapshottableFileWriter() {
    RELEASE_ASSERT(pending_data.empty() &&
                   "The BufferedSnapshottableFile must be flushed before it is destroyed.");
  }

  void Append(ByteSpanConst data) {
    // Flush every 16MB.
    if (pending_data.size() + data.size() > 16 * 1024 * 1024) {
      Flush();
    }

    pending_data.insert(pending_data.end(), data.begin(), data.end());
  }

  void Flush() {
    file.Append(pending_data);
    pending_data.clear();
  }

  template <typename T>
  void AppendStaticType(const T& value) {
    static_assert(traits::IsDefinitelyTriviallyComparable<T>);
    Append(ByteSpanConst(reinterpret_cast<const std::uint8_t*>(&value), sizeof(T)));
  }

private:
  SnapshottableFile& file;
  std::vector<std::uint8_t> pending_data;
};

}  // namespace somnia