#include <fcntl.h>

#include "cabinet.h"

#include "somnia/lib/metrics.h"

namespace somnia {

inline GaugeMetric<std::uint64_t> kCabinetNumContractInMemoryCache{
    "cabinet_num_contracts_in_memory_cache"};
inline GaugeMetric<std::uint64_t> kCabinetNumBytesInMemoryCache{
    "cabinet_num_bytes_in_memory_cache"};
inline GaugeMetric<std::uint64_t> kCabinetDbFileSize{"cabinet_db_file_size"};
inline ThreadUnsafeCounterMetric<std::uint64_t> kCabinetNumContracts{"cabinet_num_contracts"};

namespace cabinet {

Cabinet::Cabinet(CabinetParameters parameters, const std::string& database_file)
: parameters{parameters}, database_file{database_file} {}

const Cabinet::ContractKey Cabinet::AddContract(ByteSpanConst code) {
  // Create the contract key, which is a pointer into the database file.
  ContractKey key;
  key.offset_in_db_file = database_file.SizeBytes();
  key.size_in_db_file = code.size();

  // Then append the data to the database file.
  database_file.Append(code);

  kCabinetNumContracts.Increment();
  return key;
};

Cabinet::ContractHandle Cabinet::GetContractHandle(const ContractKey& key) {
  ContractHandle handle(*this, key);
  return handle;
}

void Cabinet::GetContractWithoutModifyingCache(const ContractKey& key,
                                               std::vector<std::uint8_t>& output) const {
  // Check if its cached first, returning that if so.
  auto it = in_memory_cache.find(key);
  if (it != in_memory_cache.end()) {
    RELEASE_ASSERT(!it->second->has_been_evicted);
    output = *it->second->contract_code;
    return;
  }

  // Otherwise read from disk.
  ReadContractFromDb(key, output);
}

void Cabinet::UpdateCache() {
  // Evict from cache until it is under the limit.
  while (in_memory_cache_size > parameters.max_in_memory_cache_size) {
    ContractKey& db_handle_to_evict = in_memory_cache_fifo.back();
    auto it = in_memory_cache.find(db_handle_to_evict);
    RELEASE_ASSERT(it != in_memory_cache.end() &&
                   "Entries in in_memory_cache_fifo should be keys in the "
                   "in_memory_cache");

    // Mark as evicted.
    it->second->ClearCacheEntry();

    // Evict it.
    in_memory_cache_size -= db_handle_to_evict.size_in_db_file;
    in_memory_cache.erase(it);
    in_memory_cache_fifo.pop_back();
  }

  // Update cache metrics.
  kCabinetNumContractInMemoryCache.Set(in_memory_cache.size());
  kCabinetNumBytesInMemoryCache.Set(in_memory_cache_size);
}

const std::string& Cabinet::GetCabinetFilePath() const {
  return database_file.GetFilePath();
}

Hash Cabinet::TakeSnapshot(StorageDatabase& storage_database) {
  // The snapshot of the database is the snapshot of the database file. The in-memory cache data is
  // never modified, so no need to snapshot that.
  if (parameters.save_snapshot_to_storage_database) {
    return database_file.CreateSnapshot(storage_database);
  } else {
    return database_file.CreateSnapshot(std::nullopt);
  }
}

void Cabinet::LoadSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash) {
  database_file.LoadSnapshot(storage_database, snapshot_hash);
}

bool Cabinet::EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot,
                                    std::vector<Hash>& accessed_snapshot_blobs,
                                    StorageKeyType storage_key_type, bool disable_peer_requesting) {
  return SnapshottableFile::EnsureDataForSnapshot(storage_database, snapshot,
                                                  accessed_snapshot_blobs, storage_key_type,
                                                  disable_peer_requesting);
}

const std::shared_ptr<Cabinet::CacheEntry>& Cabinet::GetContractCacheEntry(const ContractKey& key) {
  // Check if its cached first, returning that if so.
  auto it = in_memory_cache.find(key);
  if (it != in_memory_cache.end()) {
    RELEASE_ASSERT(!it->second->has_been_evicted &&
                   "If data still in cache, it shouldn't have been evicted.");
    return it->second;
  }

  // Add this to a new cache entry.
  std::shared_ptr<CacheEntry> cache_entry = std::make_shared<CacheEntry>();
  cache_entry->contract_code.emplace();
  ReadContractFromDb(key, *cache_entry->contract_code);
  cache_entry->has_been_evicted = false;
  in_memory_cache_fifo.push_front(key);
  in_memory_cache_size += key.size_in_db_file;
  const auto& [cache_entry_it, _] = in_memory_cache.emplace(key, std::move(cache_entry));

  // Return a reference to the cache line.
  return cache_entry_it->second;
}

void Cabinet::ReadContractFromDb(const ContractKey& key, std::vector<std::uint8_t>& output) const {
  output.resize(key.size_in_db_file);
  database_file.Read(key.offset_in_db_file, output);
}

}  // namespace cabinet

}  // namespace somnia
