#include "somnia/state/transaction_batch.h"

#include "somnia/data_chains/data_chain_id.h"
#include "somnia/lib/address.h"
#include "somnia/lib/collections.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_merkle_tree.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <cassert>
#include <cstddef>

using namespace somnia;

struct TransactionBatchTest : ::testing::Test {
  static constexpr std::size_t kNumUsers = 16;
  static constexpr DataChainId kDataChainId{AddressFromInt(1), 0};

  ChainParameters chain_parameters = [] {
    ChainParameters parameters;
    parameters.protocol_parameters.allow_transaction_batches = true;
    return parameters;
  }();
  TestUserSet user_set = TestUserSet::CreateNonRandomUserSet(0, kNumUsers);
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  std::uint64_t next_nonce = 0;
  BackgroundShardedExecutor background_executor{"bg_executor", 2};

  struct SubmittedTransactions {
    std::vector<TransactionOwned> valid_transactions;
    std::vector<TransactionOwned> invalid_transactions;
  };

  TransactionBatchTest() {
    // Create the singleton state.
    SingletonKey singleton_key;
    world_state_modifier.singleton_state.CreateValue(singleton_key).value();
  }

  void LinkBLSPublicKeyForAllUsers(LedgerBlockNumber block_number) {
    LinkBLSPublicKeyForUserSet(block_number, user_set);
  }

  void LinkBLSPublicKeyForUserSet(LedgerBlockNumber block_number, TestUserSet& test_user_set) {
    for (std::size_t i = 0; i < test_user_set.NumUsers(); i++) {
      const auto& user = test_user_set.test_users[i];
      // Create the account.
      EXPECT(world_state_modifier.GetOrCreateAccountHandleView(user.address));

      // Then link the BLS key.
      ASSERT_TRUE(world_state_modifier.LinkAccountBLSKey(
          block_number, user.address,
          bls::pop::ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(
              user.public_keys->GetBLSPublicKey())));
    }
  }

  TransactionOwned GenerateTransactionForUser(const TestUser& user) {
    TransactionOwned transaction;
    transaction.from = user.address;
    transaction.nonce = next_nonce++;
    transaction.execution_gas_limit = 21000;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    return transaction;
  }

  void SubmitSignedTransactionToBuilder(TransactionBatchBuilder& builder,
                                        TransactionOwned transaction) {
    const TestUser& sender_user = user_set.GetTestUser(transaction.from);
    Hash transaction_hash = TransactionBatchView::GetTransactionHashUsedForSigning(transaction);
    ecdsa::Signature non_merkle_signature =
        ecdsa::CreateSignature(transaction_hash, sender_user.private_keys->GetECDSAPrivateKey());
    builder.AddTransaction(transaction, non_merkle_signature);
    user_transactions[sender_user.address].valid_transactions.emplace_back(std::move(transaction));
  }

  void SubmitInvalidSignatureTransactionToBuilder(TransactionBatchBuilder& builder,
                                                  TransactionOwned transaction) {
    const TestUser& sender_user = user_set.GetTestUser(transaction.from);
    // Make an invalid transaction hash.
    Hash transaction_hash = smash::HashValue(sender_user.address);
    ecdsa::Signature non_merkle_signature =
        ecdsa::CreateSignature(transaction_hash, sender_user.private_keys->GetECDSAPrivateKey());
    builder.AddTransaction(transaction, non_merkle_signature);
    user_transactions[sender_user.address].invalid_transactions.emplace_back(
        std::move(transaction));
  }

  SubmittedTransactions& GetAllTransactionsFromUser(const TestUser& sender_user) {
    return user_transactions[sender_user.address];
  }

  const std::size_t GetNumOfSenderUsersWithValidTransactions() {
    std::size_t count = 0;
    for (const auto& user : user_transactions) {
      if (!user.second.valid_transactions.empty()) {
        count++;
      }
    }
    return count;
  }

  void CollectClientMerkleSignatures(TransactionBatchBuilder& builder) {
    const TransactionMerkleTree& finalised_merkle_tree = builder.GetFinalisedMerkleTree();
    for (const TestUser& user : user_set.test_users) {
      auto& transactions = GetAllTransactionsFromUser(user);

      // This test user has no valid somnia transactions, so no merkle verification needed.
      if (transactions.valid_transactions.empty()) {
        continue;
      }

      // Generate a proof for this sender.
      TransactionMerkleTree::ExhaustiveRangeProof proof =
          finalised_merkle_tree.GenerateExhaustiveRangeProofForSender(user.address);

      // Assert that transactions in the proof edges are not our own. This confirms that none of our
      // invalid transactions are included in the batch.
      ASSERT_NE(proof.left_edge.sender_address, user.address);
      ASSERT_NE(proof.right_edge.sender_address, user.address);

      // Merkle tree proof must be valid.
      ASSERT_TRUE(TransactionMerkleTree::ValidateExhaustiveRangeProof(
          finalised_merkle_tree.GetRoot(), user.address, proof));

      // And submit our signature for the merkle root.
      bls::pop::Signature merkle_signature = bls::pop::CreateSignature(
          finalised_merkle_tree.GetRoot(), user.private_keys->GetBLSPrivateKey());
      builder.SubmitMerkleSignature(user.address, merkle_signature);
    }
  }

private:
  UnorderedMap<HashableAddress, SubmittedTransactions> user_transactions;
  std::vector<std::uint8_t> storage;
};

TEST_F(TransactionBatchTest, TransactionBatchLifecycle) {
  const LedgerBlockNumber kBlsLinkBlockNumber = 1;
  LedgerBlockNumber bls_link_usable_block_number =
      kBlsLinkBlockNumber + chain_parameters.protocol_parameters.bls_link_usability_delay;

  // Pre-link BLS accounts of all users for this test.
  LinkBLSPublicKeyForAllUsers(1);

  // Then build a batch with 128 transactions.
  const std::size_t kNumTransactions = 128;
  TransactionBatchBuilder builder{chain_parameters};
  for (std::size_t i = 0; i < kNumTransactions; i++) {
    SubmitSignedTransactionToBuilder(builder,
                                     GenerateTransactionForUser(user_set.GetRandomTestUser()));
  }
  ASSERT_EQ(builder.NumTransactions(), kNumTransactions);

  // And finalise the builder, which builds the transaction merkle tree.
  builder.Finalise();

  // We should be waiting for Merkle signatures of every user that sent at least one valid
  // transaction.
  ASSERT_EQ(builder.GetNumMerkleSignaturesRemaining(), GetNumOfSenderUsersWithValidTransactions());

  // Submitted Somnia transactions must exist in the merkle tree.
  CollectClientMerkleSignatures(builder);

  // Then build the batch.
  TransactionBatchView transaction_batch = builder.BuildBatchView(world_state);
  ASSERT_EQ(transaction_batch.NumTransactions(), kNumTransactions);

  // The validation gas should be for a single merkle signature.
  ASSERT_EQ(transaction_batch.validation_gas,
            chain_parameters.protocol_parameters.bls_signature_validation_gas);

  // Run validation on the batch.
  std::vector<TransactionView> transactions;
  transactions.resize(transaction_batch.num_transactions);
  ASSERT_TRUE(transaction_batch.DecodeAndValidateBatch(
      chain_parameters, bls_link_usable_block_number, world_state, transactions));
}

TEST_F(TransactionBatchTest, TransactionBatchWithTooFewMerkleSignatures) {
  // Pre-link BLS accounts of all users for this test.
  LinkBLSPublicKeyForAllUsers(1);

  // Use fewer than `minimum_transactions_for_merkle_signature` transactions.
  const std::size_t kNumTransactions =
      chain_parameters.protocol_parameters.minimum_transactions_for_merkle_signature - 1;

  TransactionBatchBuilder builder{chain_parameters};

  // Submit the transactions along with their ECDSA signatures.
  for (std::size_t i = 0; i < kNumTransactions; ++i) {
    SubmitSignedTransactionToBuilder(builder,
                                     GenerateTransactionForUser(user_set.GetRandomTestUser()));
  }

  // Finalise the batch.
  builder.Finalise();

  // Submit the merkle signatures.
  CollectClientMerkleSignatures(builder);

  // Build the batch.
  TransactionBatchView transaction_batch = builder.BuildBatchView(world_state);
  ASSERT_EQ(transaction_batch.NumTransactions(), kNumTransactions);

  // There should be no Merkle signature, despite all clients adding their merkle signatures. This
  // is due to their being fewer than `minimum_transactions_for_merkle_signature` transactions.
  ASSERT_FALSE(transaction_batch.merkle_aggregate_signature);

  // And all transactions should have an ECDSA signature.
  ASSERT_EQ(transaction_batch.non_merkle_signatures.size(), kNumTransactions);

  // And the total validation cost should be such that all transactions are ECDSA signed.
  ASSERT_EQ(transaction_batch.validation_gas,
            kNumTransactions * chain_parameters.protocol_parameters.ecdsa_validation_gas);
}