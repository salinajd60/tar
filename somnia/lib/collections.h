#pragma once

#include "absl/base/internal/endian.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"

namespace somnia {

template <typename K, typename V, typename Compare = std::less<K>>
using OrderedMap = absl::btree_map<K, V, Compare>;

template <typename K>
using OrderedSet = absl::btree_set<K>;

template <typename K, typename V, class Hash = absl::container_internal::hash_default_hash<K>>
using UnorderedMap = absl::flat_hash_map<K, V, Hash>;

template <typename K, class Hash = absl::container_internal::hash_default_hash<K>>
using UnorderedSet = absl::flat_hash_set<K, Hash>;

template <typename T, size_t N>
using SmallVector = absl::InlinedVector<T, N>;

}  // namespace somnia