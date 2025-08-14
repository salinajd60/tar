#include "somnia/ice/ice.h"
#include "somnia/ice/ice_background_worker.h"
#include "somnia/smash/smash.h"

namespace somnia::ice {

template <typename Key, typename Value>
IceDb<Key, Value>::IceDb(IceParameters parameters) : parameters{parameters} {
  // Check if Value is a versioned smash type.
  if constexpr (smash::HasGetPrefixSizeForPrefixVersion<Value>) {
    static_assert(smash::HasSmashVersionType<Value>,
                  "Ice Values which implements prefix versions must explicitly define a "
                  "SmashVersion type so that they can be versioned by Ice parameters.");
  }
}

template <typename Key, typename Value>
void IceDb<Key, Value>::Tick(StorageDatabase& storage_database, UnixTimestampMillis current_time,
                             const Hash& random_seed) {
  database_state.Tick(storage_database, current_time, random_seed);
}

template <typename Key, typename Value>
void IceDb<Key, Value>::LoadSnapshot(StorageDatabase& storage_database,
                                     const IceSnapshot& snapshot) {
  database_state.LoadSnapshot(storage_database, snapshot);
}

template <typename Key, typename Value>
IceSnapshot IceDb<Key, Value>::TakeBlockingSnapshot(StorageDatabase& storage_database) {
  return database_state.TakeSnapshot(storage_database);
}

template <typename Key, typename Value>
void IceDb<Key, Value>::ChangeCacheSize(StorageDatabase& storage_database,
                                        std::uint64_t new_num_elements) {
  database_state.ChangeCacheSize(storage_database, new_num_elements);
}

template <typename Key, typename Value>
Optional<Value> IceDb<Key, Value>::TryGetValueFromImmutableBlock(const Hash& block_hash,
                                                                 const Key& key,
                                                                 bool& block_present) const {
  return database_state.TryGetValueFromImmutableBlock(block_hash, key, block_present);
}

template <typename Key, typename Value>
void IceDb<Key, Value>::DebugPrint() {
  database_state.DebugPrint();
}

template <typename Key, typename Value>
const IceParameters& IceDb<Key, Value>::GetParameters() const {
  return parameters;
}

template <typename Key, typename Value>
void IceDb<Key, Value>::SetVersionedParameters(StorageDatabase& storage_database,
                                               const IceVersionedParameters& versioned_parameters) {
  database_state.SetVersionedParameters(storage_database, versioned_parameters);
}

template <typename Key, typename Value>
void IceDb<Key, Value>::AssertDatabasesAreEquivalent(const IceDb<Key, Value>& other) const {
  database_state.AssertIsEquivalent(other.database_state);
}

template <typename Key, typename Value>
void IceDb<Key, Value>::ForEachKey(FunctionView<void(const Key&)> callback) const {
  database_state.ForEachKey(callback);
}

}  // namespace somnia::ice