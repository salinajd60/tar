#pragma once

#include "somnia/ice/common.h"

namespace somnia::ice {

template <typename K, typename V>
struct IceModifier;

// This is a handle to a given value, which will stay valid until the database is destroyed or the
// key is deleted (e.g. during a transaction revertion which added the key). It holds a reference to
// the value, and refetches the value whenever the database invalidates it's references.
//
// An IceHandleView takes a reference to the key it has been given, so that key must outlive the
// handle view.
template <typename Key, typename Value>
struct IceHandleView {
  FORCE_INLINE const Key& GetKey() const {
    return *key;
  }

  FORCE_INLINE Value& operator*() {
    EnsureValueIsLoaded();
    return *value;
  }

  FORCE_INLINE Value* operator->() {
    EnsureValueIsLoaded();
    return value;
  }

private:
  const Key* key;
  Value* value;
  IceModifier<Key, Value>* modifier;
  IceReferenceIterationId safe_reference_iteration_id;

  IceHandleView(IceModifier<Key, Value>& modifier, const Key& key, Value& value)
  : key{&key}
  , value{&value}
  , modifier{&modifier}
  , safe_reference_iteration_id{modifier.GetCurrentReferenceIterationId()} {}

  FORCE_INLINE void EnsureValueIsLoaded() {
    if (UNLIKELY(safe_reference_iteration_id != modifier->GetCurrentReferenceIterationId())) {
      ReloadValue();
    }
  }

  NO_INLINE void ReloadValue() {
    // The reference to value has been invalidated. Look for the value again.
    Result<Optional<Value&>> new_value = modifier->GetReference(*key);
    // This handle can only be dereferenced when the caller knows it has not been deleted.
    RELEASE_ASSERT(new_value && *new_value);
    value = &(**new_value);
  }

  template <typename K, typename V>
  friend struct IceModifier;
};

}  // namespace somnia::ice