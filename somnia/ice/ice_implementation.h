#pragma once

#include "somnia/ice/ice.impl.h"
#include "somnia/ice/ice_database_state.impl.h"
#include "somnia/ice/immutable_block.impl.h"
#include "somnia/ice/lru_cache.impl.h"
#include "somnia/lib/traits.h"

// The following macros allow for explicit instantiation of the Ice database templated classes and
// functions. This is to ensure that any template specialization required for execution are always
// present and compiled in the transaction executor binaries.

// Instantiates functions of `IceDatabaseState` with a particular ResourceManager class.
#define IMPLEMENT_ICE_DB_STATE_FUNCTIONS(Key, Value, ResourceManager)                          \
  template somnia::Result<Optional<Value>>                                                     \
  somnia::ice::internal::IceDatabaseState<Key, Value>::GetOutOfCacheKey<ResourceManager>(      \
      bool use_local_block_cache, const Key& key, ResourceManager& resource_manager) const;    \
  template somnia::Result<Value&>                                                              \
  somnia::ice::internal::IceDatabaseState<Key, Value>::AddKeyToInMemoryCache<ResourceManager>( \
      const Key& key, const Value& value,                                                      \
      somnia::ice::IceReferenceIterationId& reference_iteration_id,                            \
      ResourceManager& resource_manager);

// Instantiates all Ice database classes with a pair of Key/Value classes.
#define IMPLEMENT_ICE_DB(Key, Value)                                                \
  template struct somnia::ice::IceDb<Key, Value>;                                   \
  template struct somnia::ice::internal::IceDatabaseState<Key, Value>;              \
  template struct somnia::ice::internal::ApproximateLRUCache<Key, Value>;           \
  IMPLEMENT_ICE_DB_STATE_FUNCTIONS(Key, Value, somnia::ice::TestGasResourceManager) \
  IMPLEMENT_ICE_DB_STATE_FUNCTIONS(Key, Value, somnia::ice::NoOpResourceManager)
