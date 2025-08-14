#pragma once

#include "somnia/lib/common.h"

namespace somnia {

// This is a standard O(1) implementation of an LRU cache using a hash map and a linked list.
template <typename K, typename V>
struct LRUCache {
  LRUCache(std::size_t max_capacity) : max_capacity{max_capacity} {
    RELEASE_ASSERT(max_capacity > 0);
  }

  Optional<V&> Get(const K& key) {
    auto it = elements.find(key);
    if (it == elements.end()) {
      // This key does not exist.
      return std::nullopt;
    }

    // Move the key to the front of the queue.
    item_queue.erase(it->second.second);
    item_queue.push_front(key);
    it->second.second = item_queue.begin();

    // And return a pointer to the value.
    return it->second.first;
  }

  V& Add(K key, V value) {
    // See if we already have this key. This will move the key to the front of the queue if it
    // exists.
    Optional<V&> existing_value = Get(key);
    if (existing_value) {
      // The key exists. Just set the value.
      *existing_value = value;
      return *existing_value;
    }

    // We need to add this key. See if we need to remove another element from the cache.
    if (elements.size() == max_capacity) {
      // Remove the oldest key.
      DEBUG_ASSERT(elements.size() == item_queue.size());
      DEBUG_ASSERT(max_capacity > 0);
      const K& key_to_remove = item_queue.back();
      elements.erase(key_to_remove);
      item_queue.pop_back();
    }

    // Add this key and value.
    item_queue.push_front(key);
    elements.emplace(key, std::pair<V, ListPointer>{std::move(value), item_queue.begin()});
    return elements.at(key).first;
  }

private:
  using ListPointer = typename std::list<K>::iterator;

  std::size_t max_capacity = 0;
  UnorderedMap<K, std::pair<V, ListPointer>> elements;
  std::list<K> item_queue;
};

}  // namespace somnia