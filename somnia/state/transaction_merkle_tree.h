#pragma once

#include "somnia/crypto/merkle_tree.h"
#include "somnia/lib/address.h"
#include "somnia/lib/collections.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/state/transaction.h"
#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace somnia {

// The TransactionMerkleTree class is a specialised sorted Merkle Tree data structure that provides
// stronger security guarantees around the membership and non-membership of data chain transactions.

// The purpose of this data structure is to provide clients  certainty that the produced Merkle Tree
// for aggregate BLS signing:
//  1) Contains every transaction expected to be included by the signing User, and
//  2) Does not contain any transaction that are not known to the signing User.

// This is to prevent an attack vector where a Validator node can include a fake user transaction
// among valid ones, and have the Merkle root be incorrectly signed by the sending address.

// The TransactionMerkleTree is analogous to a standard Merkle Tree with an interface to generate
// and validate a proof given the Merkle Root. However, instead of proving for a membership of one
// element, the TransactionMerkleTree proves a membership of a contiguous range of sorted elements
// in the tree, via the "RangeProof".

// The TransactionMerkleTree must be produced from a sorted list of transactions, with an ordering
// logic that must be kept consistent between the builder and validator of the tree. In this case,
// transactions are ordered based on sender address and signed transaction hash, such that all
// transactions from the same user are stored contiguously.

// Given the "RangeProof" defined below, a sender client can validate their transaction range as
// follows:
//  0. Validate that both the left edge and right edge transactions are approved (this is done by
//  the client externally to this system by their preferred heuristic; e.g. the client can verify
//  that these transactions were not sent under their address).
//  1. Append the left and right edge transactions to range of elements being proven.
//  2. Using the left and right siblings, produce a subtreee of the original Merkle Tree up to the
//  LCA of the left and right edge nodes.
//  3. Validate that the LCA hash is contained in the original Merkle tree.
//
// Since the transactions are sorted by address (which is then verified by other validator nodes),
// this provides a guarantee that the merkle tree does not contain any other transaction with the
// sender's address outside of the range known to the sender.
struct TransactionMerkleTree {
  struct Transaction {
    Address sender_address;
    Hash transaction_hash;

    auto CollectProperties() const {
      return smash::Properties(sender_address, transaction_hash);
    }

    Hash CalculateMerkleHash() const {
      return smash::HashMessage<"transaction_merkle_tree_txn">(sender_address, transaction_hash);
    }

    // Transactions in the merkle tree must have a unique and deterministic ordering across
    // validator nodes and clients. Transactions of the same sender address are contiguously sorted
    // so users can verify ranges of transactions batched by address, and verify that no other
    // transactions with said address exists in the tree outside their known range.
    bool operator<(const Transaction& other) const {
      if (sender_address == other.sender_address) {
        return transaction_hash < other.transaction_hash;
      } else {
        return sender_address < other.sender_address;
      }
    }

    bool operator==(const Transaction& other) const = default;

    static Transaction Min() {
      return {ZeroAddress(), HashFromInt(0)};
    }

    static Transaction Max() {
      return {MaxAddress(), HashFromInt(~0)};
    }
  };

  // Proof that a transaction range is both present in a tree, and exhaustive (i.e. contains all
  // transactions of a particular sender).
  struct ExhaustiveRangeProof {
    // The element immediately preceeding the first element in the range. This must have a sender
    // distinct from the range sender.
    Transaction left_edge;
    // The element immediately succeeding the last element in the range. This must have a sender
    // distinct from the range sender.
    Transaction right_edge;
    // Sibling nodes of the left and right edge nodes respectively for each level up to their LCA.
    // An empty value indicates that their sibling should be taken from the range instead.
    std::vector<Optional<Hash>> left_edge_siblings;
    std::vector<Optional<Hash>> right_edge_siblings;
    // The Lowest Common Ancestor node of the left and right edge nodes, and its merkle proof.
    Hash lca_hash;
    MerkleTree::Proof lca_merkle_proof;
    // These are the transaction included in the range, that this proof is proving. These are
    // included so a proving client knows that is trying to be included.
    std::vector<Transaction> included_transactions;

    auto CollectProperties() const {
      return smash::Properties(left_edge, right_edge, left_edge_siblings, right_edge_siblings,
                               lca_hash, lca_merkle_proof, included_transactions);
    }
  };

  // This will modify the passed in transactions vector (by sorting them).
  void LoadTransactions(std::vector<Transaction>& transactions, bool build_to_query_elements) {
    sorted_element_indexes.clear();
    sorted_elements.clear();
    can_query_elements = build_to_query_elements;

    // Sort the transactions.
    std::sort(transactions.begin(), transactions.end());

    // Assert that there are no identical transactions (as these would have a non-deterministic
    // order). In other words, assert the transactions are strictly ordered.
    for (std::size_t i = 1; i < transactions.size(); i++) {
      RELEASE_ASSERT(transactions[i - 1] < transactions[i]);
    }

    // Whilst not strictly necessary, adding a minimum and maximum element ensures any range always
    // has at least 1 transaction outside that range on either side. Doing this makes the proof
    // generation/validation logic simpler.
    sorted_elements.emplace_back(Transaction::Min());
    sorted_elements.insert(sorted_elements.end(), std::make_move_iterator(transactions.begin()),
                           std::make_move_iterator(transactions.end()));
    sorted_elements.emplace_back(Transaction::Max());

    RELEASE_ASSERT(std::is_sorted(sorted_elements.begin(), sorted_elements.end()));

    static thread_local std::vector<Hash> hashed_elements;
    hashed_elements.clear();
    for (std::size_t i = 0; i < sorted_elements.size(); i++) {
      hashed_elements.emplace_back(sorted_elements[i].CalculateMerkleHash());
    }

    // If we are building in order to query elements, we need to index the elements to their index.
    if (build_to_query_elements) {
      sorted_element_indexes.reserve(sorted_elements.size());
      sender_to_first_index.reserve(sorted_elements.size());
      for (std::size_t i = 0; i < sorted_elements.size(); i++) {
        sorted_element_indexes.emplace(hashed_elements[i], i);
        if (!sender_to_first_index.contains(sorted_elements[i].sender_address)) {
          sender_to_first_index.emplace(sorted_elements[i].sender_address, i);
        }
      }
    }

    // Then load into the merkle tree.
    merkle_tree.LoadElements(hashed_elements, build_to_query_elements);
  }

  // Generate an `ExhaustiveRangeProof`. This function assumes (and does not check):
  // - The senders of `left_element`, `right_element` and all transactions between are the same and
  // equal to the range sender.
  // - This range is exhaustive, i.e. the elements preceeding `left_element` and proceeding
  // `right_element` have senders that are distinct from the range sender.
  ExhaustiveRangeProof GenerateExhaustiveRangeProof(const Transaction& left_element,
                                                    const Transaction& right_element) const {
    const Hash left_element_merkle_hash = left_element.CalculateMerkleHash();
    const Hash right_element_merkle_hash = right_element.CalculateMerkleHash();
    RELEASE_ASSERT(can_query_elements);
    RELEASE_ASSERT(left_element < right_element || left_element == right_element);
    RELEASE_ASSERT(sorted_element_indexes.count(left_element_merkle_hash));
    RELEASE_ASSERT(sorted_element_indexes.count(right_element_merkle_hash));

    // Find edge elements immediately preceeding and succeeding this range. Both of them should
    // always be within the merkle tree index.
    std::size_t left_edge_index = sorted_element_indexes.at(left_element_merkle_hash) - 1;
    std::size_t right_edge_index = sorted_element_indexes.at(right_element_merkle_hash) + 1;
    RELEASE_ASSERT(left_edge_index >= 0);
    RELEASE_ASSERT(right_edge_index < sorted_elements.size());

    // Include these edge elements in our proof.
    ExhaustiveRangeProof lca_proof{sorted_elements[left_edge_index],
                                   sorted_elements[right_edge_index]};

    // And include the actual transactions we are including in the proof.
    lca_proof.included_transactions.assign(sorted_elements.begin() + left_edge_index + 1,
                                           sorted_elements.begin() + right_edge_index);

    // Find the Lowest Common Ancestor of the edge elements.
    Hash left_edge_hash = lca_proof.left_edge.CalculateMerkleHash();
    Hash right_edge_hash = lca_proof.right_edge.CalculateMerkleHash();
    const auto [lca_hash, lca_merkle_proof] =
        merkle_tree.GetLCAWithProof(left_edge_hash, right_edge_hash);

    // Include the LCA hash and its merkle proof in our proof.
    lca_proof.lca_hash = lca_hash;
    lca_proof.lca_merkle_proof = lca_merkle_proof;

    // Build up a list of siblings of the left and right edge nodes to make up the LCA node that are
    // outside our element range.
    MerkleTree::Proof left_proof = merkle_tree.GenerateProof(left_edge_hash);
    MerkleTree::Proof right_proof = merkle_tree.GenerateProof(right_edge_hash);
    RELEASE_ASSERT(left_proof.siblings.size() == right_proof.siblings.size());

    for (std::size_t i = 0; i < left_proof.siblings.size(); i++) {
      const MerkleTree::Proof::Sibling& left_sibling = left_proof.siblings[i];
      const MerkleTree::Proof::Sibling& right_sibling = right_proof.siblings[i];

      if (left_sibling.hash == right_sibling.hash) {
        // We have the same sibling, therefore we are at the Lowest Common Ancestor
        break;
      }

      if (left_sibling.is_left) {
        // This sibling is to the left of our left-most node. Include it in our proof.
        lca_proof.left_edge_siblings.emplace_back(left_sibling.hash);
      } else {
        // This sibling is to the right of our left-most node and therefore can be constructed from
        // our range.
        lca_proof.left_edge_siblings.emplace_back(std::nullopt);
      }

      if (!right_sibling.is_left) {
        // This sibling is to the right of our right-most node. Include it in our proof.
        lca_proof.right_edge_siblings.emplace_back(right_sibling.hash);
      } else {
        // This sibling is to the left of our right-most node and therefore can be constructed from
        // our range.
        lca_proof.right_edge_siblings.emplace_back(std::nullopt);
      }
    }

    return lca_proof;
  }

  // This will generate a proof for all transactions from this sender. This assumes there is at
  // least one transaction from this sender.
  ExhaustiveRangeProof
  GenerateExhaustiveRangeProofForSender(const Address& transaction_sender) const {
    // Find the smallest and largest transaction from this sender.
    std::uint64_t first_transaction_index = sender_to_first_index.at(transaction_sender);
    std::uint64_t last_transaction_index = first_transaction_index;
    while (true) {
      // We must eventually get to the maximum element, which must not be this sender.
      RELEASE_ASSERT(last_transaction_index + 1 < sorted_elements.size());
      if (sorted_elements[last_transaction_index + 1].sender_address == transaction_sender) {
        // There is another transaction from this sender.
        last_transaction_index++;
      } else {
        // We are at the edge of this sender.
        break;
      }
    }
    RELEASE_ASSERT(first_transaction_index < sorted_elements.size());
    RELEASE_ASSERT(last_transaction_index < sorted_elements.size());
    RELEASE_ASSERT(sorted_elements[first_transaction_index].sender_address == transaction_sender);
    RELEASE_ASSERT(sorted_elements[last_transaction_index].sender_address == transaction_sender);

    // Then generate the proof from these transactions.
    return GenerateExhaustiveRangeProof(sorted_elements[first_transaction_index],
                                        sorted_elements[last_transaction_index]);
  }

  // Validate a Merkle exhaustive range proof. This will prove that `proof.included_transactions`
  // are all from `range_sender`, and that it includes the only transactions in the batch from
  // `range_sender`.
  static bool ValidateExhaustiveRangeProof(const Hash& root_hash, const Address& range_sender,
                                           const ExhaustiveRangeProof& proof) {
    // Ensure range contains at least one transaction.
    if (proof.included_transactions.empty()) {
      return false;
    }

    // Verify that the included transactions are sorted.
    if (!std::is_sorted(proof.included_transactions.begin(), proof.included_transactions.end())) {
      return false;
    }

    // To validate an exhaustive range proof, we need to do two things:
    // 1. Check that the range is an exhaustive range.
    // 2. Check that the range is present in the Merkle tree.

    // To check that the range is an exhaustive range, we check two main things:
    // - All transactions in the range have the same sender (the range sender).
    // - All transactions outside the range have senders distinct from the range sender.

    // Same sender in range check.
    for (const auto& transaction : proof.included_transactions) {
      if (transaction.sender_address != range_sender) {
        return false;
      }
    }

    // Different senders outside range check: As the Merkle tree is sorted, we need only check that
    // the edges (i.e. the transactions immediately preceeding and proceeding the range) to verify
    // this.
    if (proof.left_edge.sender_address == range_sender ||
        proof.right_edge.sender_address == range_sender) {
      return false;
    }

    // Now we check that the range is present in the Merkle tree. To validate the proof,
    // we attempt to recreate the LCA node hash, and validate a regular Merkle proof to ensure this
    // subtree is present in the Merkle tree.

    // Populate the lowest level elements, adding the left and right edges to the range.
    std::vector<Hash> current_level_elements;
    current_level_elements.emplace_back(proof.left_edge.CalculateMerkleHash());
    for (const auto& elem : proof.included_transactions) {
      current_level_elements.emplace_back(elem.CalculateMerkleHash());
    }
    current_level_elements.emplace_back(proof.right_edge.CalculateMerkleHash());

    std::size_t current_level = 0;
    std::size_t next_index = 0;
    while (current_level_elements.size() > 1) {
      std::vector<Hash> next_level_elements;
      auto& left_sibling = proof.left_edge_siblings[current_level];
      auto& right_sibling = proof.right_edge_siblings[current_level];

      // Check if we have a sibling on the left side of this level.
      if (left_sibling) {
        // Match it with the first node in our current level.
        next_level_elements.emplace_back(
            MerkleTree::CombineHashForNode(*left_sibling, current_level_elements[next_index++]));
      }

      // Construct the next level nodes from the rest of our current level nodes, combining two
      // nodes at a time.
      while (next_index < current_level_elements.size() - 1) {
        Hash left_hash = current_level_elements[next_index++];
        Hash right_hash = current_level_elements[next_index++];
        next_level_elements.emplace_back(MerkleTree::CombineHashForNode(left_hash, right_hash));
      }

      // Check if we have a sibling on the right side of this level.
      if (right_sibling) {
        // Try match it with the last node in our current level.
        if (next_index == current_level_elements.size()) {
          // We've run out of elements at the current level. This proof is invalid due to a mismatch
          // in number of elements in the range.
          return false;
        }
        next_level_elements.emplace_back(
            MerkleTree::CombineHashForNode(current_level_elements[next_index++], *right_sibling));
      }

      current_level_elements = next_level_elements;
      current_level++;
      next_index = 0;
    }

    if (current_level_elements[0] != proof.lca_hash) {
      // Our constructed LCA does not match the given LCA. This proof is invalid due to a mismatch
      // in one or more elements in the range.
      return false;
    }

    // Finally, validate that the LCA node exists in the merkle tree.
    return MerkleTree::ValidateProof(root_hash, proof.lca_hash, proof.lca_merkle_proof);
  }

  Hash GetRoot() const {
    return merkle_tree.GetRoot();
  }

private:
  UnorderedMap<HashableHash, std::size_t> sorted_element_indexes;
  UnorderedMap<HashableAddress, std::size_t> sender_to_first_index;
  std::vector<Transaction> sorted_elements;
  MerkleTree merkle_tree;
  bool can_query_elements = false;
};

}  // namespace somnia