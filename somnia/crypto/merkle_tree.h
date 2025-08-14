#pragma once

#include "somnia/lib/blake.h"
#include "somnia/smash/smash.h"

namespace somnia {

struct MerkleTree {
  struct Proof {
    struct Sibling {
      bool is_left;
      Hash hash;

      auto CollectProperties() const {
        return smash::Properties(is_left, hash);
      }
    };
    std::vector<Sibling> siblings;

    auto CollectProperties() const {
      return smash::Properties(siblings);
    }
  };

  void LoadElements(const std::vector<Hash>& elements, bool build_to_query_elements) {
    // Reset the merkle tree.
    for (auto& level : allocated_levels) {
      level.nodes.clear();
    }
    num_used_levels = 0;
    hash_to_first_level_position.clear();
    can_query_elements = build_to_query_elements;

    if (elements.size() == 0) {
      // There are no elements so we will have no levels.
      return;
    }

    // Add all elements into the base level.
    GetLevel(0).nodes = elements;

    // If we are building in order to query elements and proofs, we need to build an index of
    // elements to index.
    if (build_to_query_elements) {
      hash_to_first_level_position.reserve(elements.size());
      for (std::size_t i = 0; i < elements.size(); i++) {
        hash_to_first_level_position[elements[i]] = i;
      }
    }

    // Then half each level by pairing elements until we get to a single root.
    while (GetLevel(num_used_levels - 1).nodes.size() > 1) {
      std::size_t previous_level_index = num_used_levels - 1;
      std::size_t new_level_index = num_used_levels;

      // These references will remain valid as new_level is after previous_level.
      Level& new_level = GetLevel(new_level_index);
      Level& previous_level = GetLevel(previous_level_index);

      DEBUG_ASSERT(new_level.nodes.empty());
      DEBUG_ASSERT(!previous_level.nodes.empty());
      new_level.nodes.resize((previous_level.nodes.size() + 2 - 1) / 2);
      for (std::size_t i = 0; i < new_level.nodes.size(); i++) {
        Hash left_hash = previous_level.nodes[2 * i];
        Hash right_hash = ZeroHash();
        if (2 * i + 1 < previous_level.nodes.size()) {
          right_hash = previous_level.nodes[2 * i + 1];
        }
        new_level.nodes[i] = CombineHashForNode(left_hash, right_hash);
      }
    }
  }

  Hash GetRoot() const {
    if (num_used_levels == 0) {
      return ZeroHash();
    } else {
      DEBUG_ASSERT(GetLevel(num_used_levels - 1).nodes.size() == 1);
      return GetLevel(num_used_levels - 1).nodes[0];
    }
  }

  Proof GenerateProof(const Hash& element) const {
    RELEASE_ASSERT(can_query_elements);
    RELEASE_ASSERT(HasElement(element));
    return GenerateProofInternal(hash_to_first_level_position.at(element), 0);
  }

  static bool ValidateProof(const Hash& root_hash, const Hash& element, const Proof& proof) {
    // Start with the element and hash along with the siblings.
    Hash current_hash = element;
    for (const auto& sibling : proof.siblings) {
      if (sibling.is_left) {
        current_hash = CombineHashForNode(sibling.hash, current_hash);
      } else {
        current_hash = CombineHashForNode(current_hash, sibling.hash);
      }
    }

    return current_hash == root_hash;
  }

  std::pair<Hash, Proof> GetLCAWithProof(const Hash& element1, const Hash& element2) const {
    RELEASE_ASSERT(can_query_elements);
    RELEASE_ASSERT(hash_to_first_level_position.count(element1));
    RELEASE_ASSERT(hash_to_first_level_position.count(element2));

    std::size_t current_level = 0;
    std::size_t index_1 = hash_to_first_level_position.at(element1);
    std::size_t index_2 = hash_to_first_level_position.at(element2);
    while (index_1 != index_2) {
      current_level++;
      index_1 /= 2;
      index_2 /= 2;
    }

    return std::pair{GetLevel(current_level).nodes[index_1],
                     GenerateProofInternal(index_1, current_level)};
  }

  static Hash CombineHashForNode(const Hash& hash1, const Hash& hash2) {
    return smash::HashMessage<"merkle_node">(hash1, hash2);
  }

  bool HasElement(const Hash& element) const {
    RELEASE_ASSERT(can_query_elements);
    return hash_to_first_level_position.count(element);
  }

private:
  Proof GenerateProofInternal(std::size_t element_index, std::size_t level_index) const {
    RELEASE_ASSERT(level_index < num_used_levels);
    RELEASE_ASSERT(element_index < GetLevel(level_index).nodes.size());

    std::size_t next_level_index = element_index;
    // Include the sibling at each level.
    Proof proof;
    for (std::size_t level = level_index; level + 1 < num_used_levels; level++) {
      // Find the sibling.
      std::size_t index_in_level = next_level_index;
      std::size_t index_of_sibling;
      bool sibling_is_left = index_in_level % 2 == 1;
      if (sibling_is_left) {
        index_of_sibling = index_in_level - 1;
      } else {
        index_of_sibling = index_in_level + 1;
      }

      DEBUG_ASSERT(index_of_sibling <= GetLevel(level).nodes.size());
      if (index_of_sibling < GetLevel(level).nodes.size()) {
        // Use the hash of the sibling.
        proof.siblings.emplace_back(
            Proof::Sibling{sibling_is_left, GetLevel(level).nodes[index_of_sibling]});
      } else {
        // Use the zero hash.
        proof.siblings.emplace_back(Proof::Sibling{sibling_is_left, ZeroHash()});
      }

      // Go to the next level.
      next_level_index = index_in_level / 2;
    }

    DEBUG_ASSERT(ValidateProof(GetRoot(), GetLevel(level_index).nodes[element_index], proof));
    return proof;
  }

  struct Level {
    std::vector<Hash> nodes;
  };
  std::vector<Level> allocated_levels;
  std::size_t num_used_levels = 0;
  UnorderedMap<HashableHash, std::uint64_t> hash_to_first_level_position;
  bool can_query_elements = false;

  Level& GetLevel(std::size_t level_index) {
    while (level_index >= allocated_levels.size()) {
      allocated_levels.emplace_back();
    }
    num_used_levels = std::max(num_used_levels, level_index + 1);
    return allocated_levels[level_index];
  }

  const Level& GetLevel(std::size_t level_index) const {
    DEBUG_ASSERT(level_index < num_used_levels);
    DEBUG_ASSERT(level_index < allocated_levels.size());
    return allocated_levels[level_index];
  }
};

}  // namespace somnia