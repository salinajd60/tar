#include "somnia/state/transaction_merkle_tree.h"

#include "somnia/state/transaction.h"
#include "somnia/test/test_user.h"
#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "transaction_batch.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <cstddef>
#include <vector>

using namespace somnia;

TEST(MerkleTreeTest, RangeProof) {
  const std::size_t kNumUsers = 10;
  const std::size_t kNumTransactions = 10000;

  TestUserSet user_set = TestUserSet::CreateRandomUserSet(kNumUsers);

  // Generate random transactions.
  std::vector<TransactionMerkleTree::Transaction> transactions;
  ERC20TransactionGenerator transaction_generator;
  for (std::size_t i = 0; i < kNumTransactions; i++) {
    // Create the transaction.
    TransactionOwned transaction =
        transaction_generator.CreateRandomTransaction(user_set, user_set);

    // Set the `value` such that the transaction hash is always unique.
    transaction.value = i;

    // Use this to create the merkle tree transaction.
    TransactionMerkleTree::Transaction merkle_transaction{
        transaction.from, TransactionBatchView::GetTransactionHashUsedForSigning(transaction)};
    transactions.emplace_back(merkle_transaction);
  }

  // Generate Transaction Merkle Tree
  TransactionMerkleTree tree;
  tree.LoadTransactions(transactions, true);

  // Sort transactions to match Merkle tree structure.
  std::sort(transactions.begin(), transactions.end());

  // Create and validate a proof for each unique sender.
  UnorderedSet<HashableAddress> observed_senders;
  for (const auto& transaction : transactions) {
    if (observed_senders.contains(transaction.sender_address)) {
      continue;
    }

    auto range_proof = tree.GenerateExhaustiveRangeProofForSender(transaction.sender_address);
    ASSERT_TRUE(TransactionMerkleTree::ValidateExhaustiveRangeProof(
        tree.GetRoot(), transaction.sender_address, range_proof));
    observed_senders.emplace(transaction.sender_address);
  }
}
