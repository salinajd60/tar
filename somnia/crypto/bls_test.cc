#include "somnia/crypto/bls.h"
#include "somnia/lib/blake.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

struct User {
  bls::PrivateKey private_key;
  bls::PublicKey public_key;
};
std::vector<User> CreateUsers(std::size_t num) {
  std::vector<User> users;
  for (std::size_t i = 0; i < num; i++) {
    bls::PrivateKey private_key = bls::GenerateRandomPrivateKey();
    bls::PublicKey public_key = bls::GetPublicKey(private_key);
    users.emplace_back(User{private_key, public_key});
  }
  return users;
}

TEST(BLSTest, NonPopSingleSignature) {
  User user = CreateUsers(1)[0];
  Hash message = smash::HashValue(123);
  bls::non_pop::Signature signature = bls::non_pop::CreateSignature(message, user.private_key);
  ASSERT_TRUE(bls::non_pop::VerifySignature(user.public_key, message, signature));
}

TEST(BLSTest, NonPopAggregateSignature) {
  std::vector<User> users = CreateUsers(10);

  // Generate one message per user.
  std::vector<Hash> messages;
  for (std::size_t i = 0; i < users.size(); i++) {
    messages.emplace_back(smash::HashValue(i));
  }

  // Generate each signature independently.
  std::vector<bls::non_pop::Signature> user_signatures;
  for (std::size_t i = 0; i < users.size(); i++) {
    user_signatures.emplace_back(bls::non_pop::CreateSignature(messages[i], users[i].private_key));
  }

  // Then aggregate them.
  bls::non_pop::Signature aggregate_signature =
      bls::non_pop::CreateAggregateSignatureOnDifferentMessages(user_signatures);

  std::vector<bls::PublicKey> public_keys;
  for (const auto& user : users) {
    public_keys.emplace_back(user.public_key);
  }
  ASSERT_TRUE(bls::non_pop::VerifyAggregateSignatureOnDifferentMessages(aggregate_signature,
                                                                        messages, public_keys));
}

TEST(BLSTest, PopSingleSignature) {
  User user = CreateUsers(1)[0];
  Hash message = smash::HashValue(123);
  bls::pop::Signature signature = bls::pop::CreateSignature(message, user.private_key);
  ASSERT_TRUE(bls::pop::VerifySignature(user.public_key, message, signature));
}

TEST(BLSTest, PopProofOfPossession) {
  User user = CreateUsers(1)[0];
  bls::pop::ProofOfPossession proof_of_possession =
      bls::pop::CreateProofOfPossession(user.private_key);
  ASSERT_TRUE(bls::pop::VerifyProofOfPossession(user.public_key, proof_of_possession));
}

TEST(BLSTest, PopAggregateSignature) {
  std::vector<User> users = CreateUsers(10);

  // Generate one message.
  Hash message = smash::HashValue(123);

  // Generate each signature independently.
  std::vector<bls::pop::Signature> user_signatures;
  for (std::size_t i = 0; i < users.size(); i++) {
    user_signatures.emplace_back(bls::pop::CreateSignature(message, users[i].private_key));
  }

  // Then aggregate them.
  bls::pop::Signature aggregate_signature =
      bls::pop::CreateAggregateSignatureOnSameMessage(user_signatures);

  std::vector<bls::pop::ProofOfPossessedPublicKey> public_keys;
  for (const auto& user : users) {
    public_keys.emplace_back(
        bls::pop::ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(user.public_key));
  }
  ASSERT_TRUE(
      bls::pop::VerifyAggregateSignatureOnSameMessage(aggregate_signature, message, public_keys));
}
