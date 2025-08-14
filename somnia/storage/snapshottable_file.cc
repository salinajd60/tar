#include "somnia/storage/snapshottable_file.h"
#include "somnia/lib/common_basic.h"

namespace somnia {

SnapshottableFile::SnapshottableFile(const std::string& storage_database_directory) {
  // Create temporary directory inside storage database directory to store snapshots which is
  // cleared on creation of StorageDatabase
  CreateDirectoryIfNotExists(fmt::format("{}/temporaries", storage_database_directory));
  std::string file_name = fmt::format("somnia.{}_{}", TimePointToUnixSeconds(RealClock::now()),
                                      RandomInteger<std::uint64_t>());
  file_path = fmt::format("{}/temporaries/{}", storage_database_directory, file_name);
  spdlog::debug("Creating SnapshottableFile at {}", file_path);

  // Then open it.
  file_descriptor = open(file_path.c_str(), O_CREAT | O_RDWR | O_TRUNC, S_IRUSR | S_IWUSR);
  if (file_descriptor < 0) {
    spdlog::error("Error opening SnapshottableFile file {}: {}", file_path, strerror(errno));
    RELEASE_ASSERT(false);
  }
}

SnapshottableFile::~SnapshottableFile() {
  // Close the file.
  int result = close(file_descriptor);
  if (result == -1) {
    spdlog::error("Error closing SnapshottableFile {}: {}", file_path, strerror(errno));
    RELEASE_ASSERT(false);
  }
}

void SnapshottableFile::Read(std::uint64_t byte_offset, Span<std::uint8_t> output) const {
  // Read from the file using pread.
  std::uint64_t total_bytes_read = 0;
  while (total_bytes_read < output.size()) {
    auto bytes_read = pread(file_descriptor, output.data() + total_bytes_read,
                            output.size() - total_bytes_read, byte_offset + total_bytes_read);
    if (bytes_read == 0) {
      spdlog::error("Failed to read from SnapshottableFile {} at index {}: Unexpected EOF.",
                    file_path, byte_offset);
      RELEASE_ASSERT(false);
    } else if (bytes_read == -1) {
      spdlog::critical("Failed to read from SnapshottableFile {}: {}", file_path, strerror(errno));
      RELEASE_ASSERT(false);
    }
    total_bytes_read += bytes_read;
  }
}

void SnapshottableFile::Append(ByteSpanConst data) {
  // Update the file size.
  file_size += data.size();

  // Then write to the file in the appended location.
  WriteToFile(data, file_size - data.size());
}

void SnapshottableFile::Clear() {
  // Truncate the file to zero.
  int result = ftruncate(file_descriptor, 0);
  RELEASE_ASSERT(result >= 0);

  // And clear the in-memory data.
  file_size = 0;
  full_file_chunks.clear();
  full_file_chunks.shrink_to_fit();
}

void SnapshottableFile::SynchroniseToDisk() {
  int result = fsync(file_descriptor);
  RELEASE_ASSERT(result >= 0);
}

Hash SnapshottableFile::CreateSnapshot(Optional<StorageDatabase&> storage_database) {
  // Touch the existing full file chunks.
  std::vector<StorageKey> touched_storage_database_keys;
  for (const Hash& chunk_hash : full_file_chunks) {
    touched_storage_database_keys.emplace_back(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, chunk_hash));
  }
  if (storage_database) {
    storage_database->TouchProtocolTemporaryKeys(touched_storage_database_keys);
  }

  // See if we need to load any more chunks into `full_file_chunks`.
  std::vector<std::uint8_t> read_buffer;
  while (full_file_chunks.size() * kChunkSizeBytes + kChunkSizeBytes <= file_size) {
    // Read the next full chunk.
    read_buffer.resize(kChunkSizeBytes);
    Read(full_file_chunks.size() * kChunkSizeBytes, read_buffer);

    // Calculate the hash of this full chunk.
    Hash chunk_hash = BLAKE3::HashData(read_buffer);

    // Add the full chunk to the database.
    if (storage_database) {
      storage_database->SetData(StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, chunk_hash),
                                read_buffer);
    }

    // And add the hash of this full chunk.
    full_file_chunks.emplace_back(chunk_hash);
  }

  // Then read the partial chunk at the end of the file.
  std::size_t partial_chunk_size = file_size - full_file_chunks.size() * kChunkSizeBytes;
  RELEASE_ASSERT(partial_chunk_size < kChunkSizeBytes);
  read_buffer.resize(partial_chunk_size);
  Read(full_file_chunks.size() * kChunkSizeBytes, read_buffer);

  // Calculate the partial chunk hash.
  Hash partial_chunk_hash = BLAKE3::HashData(read_buffer);

  // Add the partial chunk to the database.
  if (storage_database) {
    storage_database->SetData(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, partial_chunk_hash), read_buffer);
  }

  // And temporarily add the hash of the partial chunk to `full_file_chunks`.
  full_file_chunks.emplace_back(partial_chunk_hash);

  // Then calculate the hash of all chunks together, including the partial chunk. We have to hash
  // the raw bytes of the file chunks as the snapshot blobs are addressed by their hash.
  ByteSpanConst serialised_file_chunks = StaticTypeSpanToByteSpan<Hash>(full_file_chunks);
  Hash snapshot_hash = BLAKE3::HashData(serialised_file_chunks);

  // And save all chunk hashes into the storage database.
  if (storage_database) {
    storage_database->SetData(StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash),
                              serialised_file_chunks);
  }

  // Then remove the partial chunk hash, to just keep the full chunk hashes in memory.
  full_file_chunks.pop_back();

  return snapshot_hash;
}

bool SnapshottableFile::EnsureDataForSnapshot(StorageDatabase& storage_database,
                                              const Hash& snapshot_hash,
                                              std::vector<Hash>& accessed_snapshot_blobs,
                                              StorageKeyType storage_key_type,
                                              bool disable_peer_requesting) {
  // Try and load the file chunks.
  StorageValue file_chunk_data;
  accessed_snapshot_blobs.emplace_back(snapshot_hash);
  if (!storage_database.GetOrRequestProtocolData(
          StorageKey::KeyFromHash(storage_key_type, snapshot_hash), file_chunk_data,
          disable_peer_requesting)) {
    return false;
  }

  // This must be a valid span of hashes.
  if (file_chunk_data.size() % sizeof(Hash) != 0) {
    RELEASE_ASSERT(false);
    return false;
  }
  std::size_t num_chunks = file_chunk_data.size() / sizeof(Hash);

  // And collect the storage keys for each chunk.
  std::vector<StorageKey> chunk_keys;
  for (std::size_t i = 0; i < num_chunks; i++) {
    Hash chunk = StringViewToStaticType<Hash>(
        std::string_view{file_chunk_data.data() + i * sizeof(Hash), sizeof(Hash)});
    accessed_snapshot_blobs.emplace_back(chunk);
    chunk_keys.emplace_back(StorageKey::KeyFromHash(storage_key_type, chunk));
  }

  // Then see which keys we have locally by using a bulk has data.
  std::vector<std::uint8_t> chunk_keys_are_present;
  chunk_keys_are_present.resize(chunk_keys.size());
  storage_database.HasDataBulk(chunk_keys, chunk_keys_are_present);

  // And request any chunks that we are missing.
  bool has_all_data = true;
  for (std::size_t i = 0; i < chunk_keys.size(); i++) {
    if (!chunk_keys_are_present[i]) {
      if (!disable_peer_requesting) {
        storage_database.RequestProtocolData(chunk_keys[i]);
      }
      has_all_data = false;
    }
  }

  return has_all_data;
}

void SnapshottableFile::LoadSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash) {
  // Load the file chunks array.
  StorageValue file_chunk_data;
  storage_database.GetDataChecked(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), file_chunk_data);
  std::vector<Hash> chunk_hashes;
  RELEASE_ASSERT(file_chunk_data.size() % sizeof(Hash) == 0);
  for (std::size_t i = 0; i < file_chunk_data.size() / sizeof(Hash); i++) {
    chunk_hashes.emplace_back(StringViewToStaticType<Hash>(
        std::string_view{file_chunk_data.data() + i * sizeof(Hash), sizeof(Hash)}));
  }

  // Then clear the file.
  Clear();

  // And resize it to the snapshot file size.
  file_size = EXPECT(GetFileSizeOfSnapshot(storage_database, snapshot_hash));
  int result = ftruncate(file_descriptor, file_size);
  RELEASE_ASSERT(result >= 0);

  // Then load each chunk using parallel workers. This is safe as pwrite allows concurrent writes to
  // non-overlapping offsets.
  std::size_t num_workers = IntCeilDiv<std::size_t>(std::thread::hardware_concurrency(), 2);
  std::size_t num_chunks_per_worker = IntCeilDiv(chunk_hashes.size(), num_workers);
  ParallelForEachOnNewThreads(num_workers, [&](std::size_t worker_index) {
    std::size_t start_chunk_index = worker_index * num_chunks_per_worker;
    std::size_t end_chunk_index = start_chunk_index + num_chunks_per_worker;
    start_chunk_index = std::min(start_chunk_index, chunk_hashes.size());
    end_chunk_index = std::min(end_chunk_index, chunk_hashes.size());

    // Load all chunks in this range.
    StorageValue chunk_data;
    for (std::size_t chunk_index = start_chunk_index; chunk_index < end_chunk_index;
         chunk_index++) {
      // Load the chunk data.
      storage_database.GetDataChecked(
          StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, chunk_hashes[chunk_index]),
          chunk_data);

      if (chunk_index < chunk_hashes.size() - 1) {
        // This must be a full chunk if it is not the last chunk.
        RELEASE_ASSERT(chunk_data.size() == kChunkSizeBytes);
      }

      // Write the chunk data into the file using pwrite.
      WriteToFile(StringViewToByteSpan(chunk_data), chunk_index * kChunkSizeBytes);
    }
  });

  // Load the full file chunks for all but the last chunk (as it may not be full).
  full_file_chunks = chunk_hashes;
  if (!full_file_chunks.empty()) {
    full_file_chunks.pop_back();
  }

  // Verify that the snapshot matches.
  RELEASE_ASSERT(CreateSnapshot(storage_database) == snapshot_hash);
}

Result<std::uint64_t> SnapshottableFile::GetFileSizeOfSnapshot(StorageDatabase& storage_database,
                                                               const Hash& snapshot_hash) {
  // Load the file chunks array.
  StorageValue file_chunk_data;
  TRY(storage_database.TryGetData(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), file_chunk_data));
  RELEASE_ASSERT(file_chunk_data.size() % sizeof(Hash) == 0);
  std::size_t num_chunks = file_chunk_data.size() / sizeof(Hash);
  if (num_chunks == 0) {
    // There are no file chunks, so the file is empty.
    return 0;
  }

  // Load the final file chunk.
  Hash final_chunk_hash = StringViewToStaticType<Hash>(
      std::string_view{file_chunk_data.data() + (num_chunks - 1) * sizeof(Hash), sizeof(Hash)});
  StorageValue final_chunk;
  TRY(storage_database.TryGetData(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, final_chunk_hash), final_chunk));

  // And use this to get the total file size.
  return (num_chunks - 1) * kChunkSizeBytes + final_chunk.size();
}

Result<std::vector<std::uint8_t>>
SnapshottableFile::ReadDataFromSnapshot(StorageDatabase& storage_database,
                                        const Hash& snapshot_hash, std::uint64_t byte_offset,
                                        std::uint64_t num_bytes) {
  // Load the file chunks array.
  StorageValue file_chunk_data;
  TRY(storage_database.TryGetData(
      StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_hash), file_chunk_data));
  RELEASE_ASSERT(file_chunk_data.size() % sizeof(Hash) == 0);
  std::size_t num_chunks = file_chunk_data.size() / sizeof(Hash);

  // And collect the output.
  std::vector<std::uint8_t> output;
  while (output.size() < num_bytes) {
    // Find which chunk to read.
    std::size_t file_byte_index_to_read = byte_offset + output.size();
    std::size_t chunk_index_to_read = file_byte_index_to_read / kChunkSizeBytes;
    std::size_t byte_offset_in_chunk = file_byte_index_to_read % kChunkSizeBytes;

    // The read must be within bounds of the file.
    RELEASE_ASSERT(chunk_index_to_read < num_chunks);

    // Read the chunk data.
    Hash chunk_hash = StringViewToStaticType<Hash>(std::string_view{
        file_chunk_data.data() + chunk_index_to_read * sizeof(Hash), sizeof(Hash)});
    StorageValue chunk_data;
    TRY(storage_database.TryGetData(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, chunk_hash), chunk_data));

    // Add the data from the chunk.
    RELEASE_ASSERT(byte_offset_in_chunk < chunk_data.size());
    std::uint64_t num_bytes_to_add =
        std::min(chunk_data.size() - byte_offset_in_chunk, num_bytes - output.size());
    output.insert(output.end(), chunk_data.data() + byte_offset_in_chunk,
                  chunk_data.data() + byte_offset_in_chunk + num_bytes_to_add);
  }
  return output;
}

void SnapshottableFile::WriteToFile(ByteSpanConst data, std::uint64_t file_offset) {
  RELEASE_ASSERT(file_offset + data.size() <= file_size);

  // Write to the file using pwrite.
  std::uint64_t total_bytes_written = 0;
  while (total_bytes_written < data.size()) {
    auto bytes_written =
        pwrite(file_descriptor, data.data() + total_bytes_written,
               data.size() - total_bytes_written, file_offset + total_bytes_written);
    if (bytes_written == -1) {
      spdlog::critical("Failed to write {} bytes to SnapshottableFile {} at offset {}: {}",
                       data.size(), file_path, file_offset, strerror(errno));
      RELEASE_ASSERT(false);
    }
    total_bytes_written += bytes_written;
  }
}

}  // namespace somnia