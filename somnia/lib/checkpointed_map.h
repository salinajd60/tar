#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/optional.h"

namespace somnia {

struct CheckpointedMapCheckpoint {
  std::size_t num_modifications;
};

// This map is constant to add, remove and retrieve values, but it can also perform a linear speed
// revert to a checkpoint.
template <typename Key, typename Value,
          typename Hasher = absl::container_internal::hash_default_hash<Key>>
struct CheckpointedMap {
  Optional<const Value&> Get(const Key& key) const {
    // Lookup the value in the current map.
    auto it = current_values.find(key);
    if (it != current_values.end()) {
      // The value exists.
      return it->second;
    } else {
      // The value does not exist.
      return std::nullopt;
    }
  }

  const UnorderedMap<Key, Value>& GetValues() const {
    return current_values;
  }

  std::size_t NumValues() const {
    return current_values.size();
  }

  void Set(const Key& key, const Value& value) {
    // Create the modification.
    Modification& modification = modifications.emplace_back();
    modification.key = key;
    modification.previous_value = Get(key).template map_to<Value>();

    // Then set the value in the current map.
    current_values[key] = value;
  }

  void Remove(Key key) {
    // Create the modification.
    Modification& modification = modifications.emplace_back();
    modification.key = key;
    modification.previous_value = Get(key).template map_to<Value>();

    // And remove from the current map.
    current_values.erase(key);
  }

  CheckpointedMapCheckpoint CreateCheckpoint() const {
    CheckpointedMapCheckpoint checkpoint;
    checkpoint.num_modifications = modifications.size();
    return checkpoint;
  }

  void RevertToCheckpoint(const CheckpointedMapCheckpoint& checkpoint) {
    // Revert all modifications, in reverse order.
    DEBUG_ASSERT(checkpoint.num_modifications <= modifications.size());
    for (std::int64_t i = static_cast<std::int64_t>(modifications.size()) - 1;
         i >= static_cast<std::int64_t>(checkpoint.num_modifications); --i) {
      const Modification& modification = modifications[i];
      if (modification.previous_value) {
        current_values[modification.key] = *modification.previous_value;
      } else {
        current_values.erase(modification.key);
      }
    }

    // Then remove the reverted modifications.
    modifications.resize(checkpoint.num_modifications);
  }

  void Reset() {
    current_values.clear();
    modifications.clear();
  }

private:
  struct Modification {
    Key key;
    Optional<Value> previous_value;
  };

  UnorderedMap<Key, Value, Hasher> current_values;
  std::vector<Modification> modifications;
};

}  // namespace somnia