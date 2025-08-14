#pragma once

#include "somnia/cabinet/parameters.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"
#include "somnia/lib/optional.h"
#include "somnia/storage/snapshottable_file.h"
#include "somnia/storage/storage_database.h"

namespace somnia::cabinet {

// Cabinet is a simple append-only DB for byte arrays, which we use to store contract EVM bytecode.
//
// The API is revolves around `AddContract` which takes a byte array and returns a `ContractKey`
// that can be later used to retrieve that same byte array using `GetContractHandle`.
//
// Internally Cabinet has a single file, and adding a byte array simply writes it to the end, and
// `ContractKey` simply stores the offset and size of these stored bytes.
//
// `GetContractHandle` does more than simply read the file though, it returns a `ContractHandle`,
// which refers to an entry in the in-memory cache. In the case where this cache entry has been
// evicted, there is also logic to bring the byte array back into the cache.
struct Cabinet {
private:
  // This is the data stored in a shared pointer for each cache entry. The Cabinet database, along
  // with any contract handle, holds a copy of this shared pointer, so the CacheEntry memory can
  // outlive the element in the cache itself.
  struct CacheEntry {
    // The contract code itself. This is std::nullopt only when the cache entry has been evicted.
    Optional<std::vector<std::uint8_t>> contract_code;
    // This is lazily filled in with the valid jump destinations in the bytecode, only when
    // required.
    Optional<Bitset> valid_jump_destinations;
    // When the entry gets evicted, this is set to true. All contract handles hold a shared_ptr to
    // this CacheEntry, so they can check this boolean which will outlive the last handle.
    bool has_been_evicted = false;

    void ClearCacheEntry() {
      // Mark as evicted.
      has_been_evicted = true;

      // And free the stored memory.
      contract_code.reset();
      valid_jump_destinations.reset();
    }
  };

public:
  // A handle to a contract in the contract DB. This is only valid for the DB it
  // was made for.
  struct ContractKey {
    friend struct Cabinet;
    friend struct ContractHandleHasher;
    friend struct CabinetThreadSafeReader;

    // Returns the 'zero key'. Note that this is distinct from a handle to an empty contract.
    static ContractKey Zero() {
      ContractKey key;
      key.offset_in_db_file = std::numeric_limits<std::uint64_t>::max();
      key.size_in_db_file = 0;
      return key;
    }

    // Returns true if this key is the 'zero key'.
    bool IsZero() const {
      return *this == Zero();
    }

    bool operator==(const ContractKey& other) const = default;

    std::size_t Hash() const {
      // Combine the hash of the offset and the size.
      std::size_t seed = 0;
      HashCombine(seed, offset_in_db_file);
      HashCombine(seed, size_in_db_file);
      return seed;
    }

    auto CollectProperties() const {
      return smash::Properties(offset_in_db_file, size_in_db_file);
    }

  private:
    std::uint64_t offset_in_db_file;
    std::size_t size_in_db_file;
  };

  struct ContractDbHandleHasher {
    std::size_t operator()(const ContractKey& key) const {
      return std::hash<std::uint64_t>{}(key.offset_in_db_file);
    }
  };

  // A handle to the code in memory, this has logic for bringing the code back
  // into memory in the case where it was evicted from the cache.
  //
  // The `ByteSpanConst` retrieved from dereferencing this handle is valid until the next call to
  // `UpdateCache` on the Cabinet database this is a handle for.
  struct ContractHandle {
    friend struct Cabinet;

    ByteSpanConst& operator*() {
      EnsureContractIsLoaded();
      return contract_code;
    }

    ByteSpanConst* operator->() {
      EnsureContractIsLoaded();
      return &contract_code;
    }

    // This Bitset is valid until the next call to `UpdateCache` on the underlying Cabinet database.
    const Bitset& GetValidJumpDestinations() {
      EnsureContractIsLoaded();
      if (UNLIKELY(!cache_entry->valid_jump_destinations)) {
        // This is the first time this cache entry has had its jump destinations requested. Fill in
        // the jump destinations.
        cache_entry->valid_jump_destinations.emplace();
        CalculateValidJumpDestinationsForBytecode(contract_code,
                                                  *cache_entry->valid_jump_destinations);
      }
      return *cache_entry->valid_jump_destinations;
    }

  private:
    friend struct PinnedContractHandle;
    friend struct CabinetThreadSafeReader;

    Optional<Cabinet&> cabinet;
    ContractKey key;
    std::shared_ptr<CacheEntry> cache_entry;
    ByteSpanConst contract_code;

    // A ContractHandle can be loaded from cabinet.
    ContractHandle(Cabinet& cabinet, ContractKey key) : cabinet{cabinet}, key{key} {
      cache_entry = cabinet.GetContractCacheEntry(key);
      contract_code = *cache_entry->contract_code;
    }

    // A ContractHandle can alternatively be created directly from a vector of data, which is
    // automatically kept alive until the handle and all of its copies are destroyed. This is used
    // when transactions are being executed on historical state, in which case we do not have a live
    // cabinet instance.
    ContractHandle(ContractKey key, std::vector<std::uint8_t> contract_data)
    : key{key}, cache_entry{std::make_unique<CacheEntry>(CacheEntry{std::move(contract_data)})} {
      contract_code = *cache_entry->contract_code;
    }

    void EnsureContractIsLoaded() {
      // If cache line containing this code was evicted, then contract_code is invalid, so we must
      // pull it into cache again.
      if (UNLIKELY(cache_entry->has_been_evicted)) {
        // Only cabinet cache entries ever get evicted.
        DEBUG_ASSERT(cabinet);
        cache_entry = cabinet->GetContractCacheEntry(key);
        contract_code = *cache_entry->contract_code;
      }
    }
  };

  Cabinet(CabinetParameters parameters, const std::string& storage_database_directory);

  // Adds a contract to this DB, returning a key that can be used to access the code.
  //
  // Note that this key is only valid for the database it was made from.
  const ContractKey AddContract(ByteSpanConst code);
  // Gets a handle to the byte array the provided key points to. This handle can be derefenced to a
  // `ByteSpanConst`.
  //
  // Note that the `ByteSpanConst` retrieved from dereferencing the handle should be considered
  // temporary. If long-lived access is needed keep the handle and dereference it whenever you
  // need access to the bytes.
  ContractHandle GetContractHandle(const ContractKey& key);
  // This will get a contract's code without bringing it into cache (or modifying cabinet at all).
  // This is used by the API. Note that the Linux file-system cache will still be used.
  void GetContractWithoutModifyingCache(const ContractKey& key,
                                        std::vector<std::uint8_t>& output) const;
  // This will evict entries in the cache if the cache is too large. This should be called
  // frequently. After this is called, all byte spans dereferenced from `ContractHandle` become
  // invalid (but the handles themselves remain valid and can be dereferenced again).
  void UpdateCache();
  // This is the live file which is used to store the cabinet contracts. It can be passed into a
  // `CabinetThreadSafeReader` to read contract keys from any thread.
  const std::string& GetCabinetFilePath() const;
  Hash TakeSnapshot(StorageDatabase& storage_database);
  void LoadSnapshot(StorageDatabase& storage_database, const Hash& snapshot_hash);
  static bool EnsureDataForSnapshot(StorageDatabase& storage_database, const Hash& snapshot,
                                    std::vector<Hash>& accessed_snapshot_blobs,
                                    StorageKeyType storage_key_type, bool disable_peer_requesting);

private:
  CabinetParameters parameters;
  SnapshottableFile database_file;
  UnorderedMap<ContractKey, std::shared_ptr<CacheEntry>, ContractDbHandleHasher> in_memory_cache;
  std::size_t in_memory_cache_size = 0;
  std::deque<ContractKey> in_memory_cache_fifo;

  // A ContractHandle can copy this shared pointer to guarantee access to the CacheEntry structure
  // (which will hold the contract code until it is evicted).
  const std::shared_ptr<CacheEntry>& GetContractCacheEntry(const ContractKey& key);
  void ReadContractFromDb(const ContractKey& handle, std::vector<std::uint8_t>& output) const;
};

}  // namespace somnia::cabinet

template <>
struct std::hash<somnia::cabinet::Cabinet::ContractKey> {
  std::size_t operator()(const somnia::cabinet::Cabinet::ContractKey& key) const {
    return somnia::cabinet::Cabinet::ContractDbHandleHasher{}(key);
  }
};
