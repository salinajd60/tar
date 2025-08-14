#pragma once

#include "somnia/api/tracing/api_gas_correction_tracer.h"
#include "somnia/history/history_reader.h"
#include "somnia/lib/common.h"
#include "somnia/state/transaction.h"

namespace somnia::cuthbert {

struct CuthbertDatabase {
  CuthbertDatabase(const CuthbertParameters& parameters, StorageDatabase& storage_database)
  : account_database{parameters, storage_database}
  , contract_storage_database{parameters, storage_database} {}

  NO_DISCARD bool ApplyTransactionDiff(const TransactionId& transaction_id,
                                       const api::APIPrestateTracer& transaction_state_diff) {
    // First make sure the pre-state accounts are consistent with the current world state.
    for (const auto& [address, expected_account] : transaction_state_diff.pre_state) {
      // Lookup the account state in Cuthbert.
      Optional<AccountState> actual_account = account_database.Get(address.value);

      if (!actual_account) {
        // We have not written this account yet in this run of the node, so cannot make an assertion
        // on what it should be.
        continue;
      }

      // Check the account state.
      if (actual_account->balance != expected_account.balance.value) {
        spdlog::warn(
            "Cuthbert read unexpected balance before transaction {} account {}. Expected {} got "
            "{}.",
            transaction_id, address.value, expected_account.balance.value, actual_account->balance);
        return false;
      }
      if (actual_account->nonce != expected_account.nonce) {
        spdlog::warn(
            "Cuthbert read unexpected nonce before transaction {} account {}. Expected {} got {}.",
            transaction_id, address.value, expected_account.nonce, actual_account->nonce);
        return false;
      }
      if (actual_account->code_hash.has_value() != expected_account.code.has_value()) {
        spdlog::warn(
            "Cuthbert read unexpected has code before transaction {} account {}. Expected {} got "
            "{}.",
            transaction_id, address.value, expected_account.code.has_value(),
            actual_account->code_hash.has_value());
        return false;
      }
      if (actual_account->code_hash.has_value() &&
          *actual_account->code_hash != BLAKE3::HashData(expected_account.code->data)) {
        spdlog::warn(
            "Cuthbert read unexpected code before transaction {} account {}. Expected {} got {}.",
            transaction_id, address.value, BLAKE3::HashData(expected_account.code->data),
            *actual_account->code_hash);
        return false;
      }
    }

    // Then make sure the pre-state contract storage is consistent with the current world state.
    for (const auto& [address, expected_account] : transaction_state_diff.pre_state) {
      for (const auto& [key, expected_value] : expected_account.storage) {
        // Lookup the contract state in Cuthbert.
        Optional<uint256> actual_value = contract_storage_database.Get(
            AccountStorageKey{address.value, Uint256FromHash(key.value)});

        if (!actual_value) {
          // We have not written this storage slot yet in this run of the node, so cannot make an
          // assertion on what it should be.
          continue;
        }

        if (*actual_value != Uint256FromHash(expected_value)) {
          spdlog::warn(
              "Cuthbert read unexpected storage slot before transaction {} account {} key {}. "
              "Expected {} got {}.",
              transaction_id, address.value, key.value, expected_value, *actual_value);
          return false;
        }
      }
    }

    // The pre-state is correct. Now write in the post-state to the database, so that future
    // pre-states can be checked. Note that the Cuthbert executor is what checks that the post-state
    // is correct given the pre-state.
    for (const auto& [address, account] : transaction_state_diff.post_state) {
      // Write the account state.
      AccountState account_state;
      account_state.balance = account.balance;
      account_state.nonce = account.nonce;
      if (account.code) {
        account_state.code_hash = BLAKE3::HashData(account.code->data);
      }
      account_database.Set(address.value, account_state);

      // Then write each written storage slot.
      for (const auto& [key, value] : account.storage) {
        contract_storage_database.Set(AccountStorageKey{address.value, Uint256FromHash(key.value)},
                                      Uint256FromHash(value));
      }
    }

    return true;
  }

private:
  // This is where the state is stored for each "key type" (accounts or contract storage).
  template <typename Key, typename Value>
  struct KeyTypeDatabase {
    CuthbertParameters parameters;
    // Cuthbert stores its world state in the storage database (so uses RocksDB). We namespace each
    // key with a randomised `instance_hash`, as this class must assume it starts with no state, and
    // this also namespaces the different key types. The CUTHBERT_WORLD_STATE key type has been
    // configured to be cleared on node startup, which is how this data ends up getting deleted.
    StorageDatabase& storage_database;
    Hash instance_hash = RandomHash();
    // We then cache the more recent state in-memory without writing through to the storage
    // database, as some state is very frequently written, and this avoids writing into the storage
    // database in most of those cases (with only the latest write being periodically flushed). Note
    // that presence and non-presence is cached.
    struct CacheEntry {
      CacheEntry(Optional<Value> value, bool is_dirty) : value{value}, is_dirty{is_dirty} {}

      const Optional<Value>& GetValue() const {
        return value;
      }

      void SetValue(Value new_value) {
        if (value && *value == new_value) {
          // The value is identical.
          return;
        }

        value = std::move(new_value);
        is_dirty = true;
      }

      bool IsDirty() const {
        return is_dirty;
      }

    private:
      Optional<Value> value;
      bool is_dirty = false;
    };
    UnorderedMap<Key, CacheEntry> cache;

    KeyTypeDatabase(const CuthbertParameters& parameters, StorageDatabase& storage_database)
    : parameters{parameters}, storage_database{storage_database} {}

    Optional<Value> Get(const Key& key) {
      // First look in the cache.
      auto cache_it = cache.find(key);
      if (cache_it != cache.end()) {
        return cache_it->second.GetValue();
      }

      // Otherwise look in the storage database.
      Optional<Value> value = storage_database.GetSmashData<Value>(
          StorageKey::HashCombinedKey(StorageKeyType::CUTHBERT_WORLD_STATE, instance_hash, key));

      if (cache.size() >= parameters.cuthbert_per_key_type_cache_size) {
        // Our cache is too big for a new entry, flush the existing cache.
        FlushCache();
      }

      // And add this into the cache, without marking it as dirty as this is only a read.
      cache.emplace(key, CacheEntry{value, false});
      return value;
    }

    void Set(const Key& key, const Value& value) {
      // First look in the cache.
      auto cache_it = cache.find(key);
      if (cache_it != cache.end()) {
        // We have an entry in the cache, set the value directly without writing into the storage
        // database.
        cache_it->second.SetValue(value);
        return;
      }

      // Otherwise add this as a new entry into the cache.
      if (cache.size() >= parameters.cuthbert_per_key_type_cache_size) {
        // Our cache is too big for a new entry, flush the existing cache.
        FlushCache();
      }
      cache.emplace(key, CacheEntry{value, true});
    }

    void FlushCache() {
      // Write out the entire cache into the storage database, as we have not written through the
      // writes. We only flush the dirty cache entries.
      for (const auto& [key, cache_entry] : cache) {
        if (!cache_entry.IsDirty()) {
          // This cache entry has only been read, so no need to write back to the storage database.
          continue;
        }

        if (!cache_entry.GetValue()) {
          // This has cached the non-presence of a key, so nothing to write back.
          continue;
        }

        // Save to the storage database.
        storage_database.SetSmashData(
            StorageKey::HashCombinedKey(StorageKeyType::CUTHBERT_WORLD_STATE, instance_hash, key),
            *cache_entry.GetValue());
      }

      // And clear the cache.
      cache.clear();
    }
  };

  // We store account state and contract state separately.
  struct AccountState {
    uint256 balance = 0;
    std::uint64_t nonce = 0;
    // This is set iff the account is a contract. We store the BLAKE3 hash of the code instead of
    // the code itself in order to save storage space.
    Optional<Hash> code_hash;

    auto CollectFixedProperties() const {
      return smash::FixedProperties(balance, nonce, code_hash);
    }

    bool operator==(const AccountState&) const = default;
    bool operator!=(const AccountState&) const = default;
  };
  struct AccountStorageKey {
    Address address;
    uint256 key;

    auto CollectFixedProperties() const {
      return smash::FixedProperties(address, key);
    }

    bool operator==(const AccountStorageKey&) const = default;
    bool operator!=(const AccountStorageKey&) const = default;

    template <typename H>
    friend H AbslHashValue(H h, const AccountStorageKey& c) {
      return H::combine(std::move(h), c.address, c.key);
    }
  };
  KeyTypeDatabase<Address, AccountState> account_database;
  KeyTypeDatabase<AccountStorageKey, uint256> contract_storage_database;
};

}  // namespace somnia::cuthbert