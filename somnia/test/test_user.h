#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/common_basic.h"
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace somnia {

struct TestUser {
  Address address;
  uint256 stake;
  Optional<crypto::PrivateKeys> private_keys;
  Optional<crypto::PublicKeys> public_keys;
  Optional<bls::pop::ProofOfPossession> proof_of_possession;

  auto CollectProperties() const {
    return smash::Properties(private_keys, public_keys, proof_of_possession, address);
  }

  static TestUser CreateRandomUser(bool with_keys = true);
  static TestUser CreateNonRandomUser(std::uint64_t seed, bool with_keys = true);
  static std::vector<TestUser> CreateRandomUsers(std::size_t num, bool with_keys = true);
  static std::vector<TestUser> CreateNonRandomUsers(std::uint64_t seed, std::size_t num,
                                                    bool with_keys = true);
};

struct TestUserSet {
  // An inclusive range of user indexes.
  struct Range {
    std::size_t start_index;
    std::size_t num_users;

    // Splits the user range into `num_splits` roughly equal ranges.
    std::vector<Range> Split(std::size_t num_splits) const {
      std::vector<Range> result;
      std::size_t num_users_per_split = (num_users + num_splits - 1) / num_splits;
      for (int i = 0; i < num_splits; i++) {
        std::size_t split_start_index = i * num_users_per_split;
        std::size_t split_end_index = (i + 1) * num_users_per_split;
        split_start_index = std::min(split_start_index, num_users);
        split_end_index = std::min(split_end_index, num_users);
        result.emplace_back(start_index + split_start_index, split_end_index - split_start_index);
      }
      return result;
    }

    // Takes N from a range, returning that range and the range left over.
    std::pair<Range, Range> TakeN(std::size_t n) const {
      Range range1;
      range1.start_index = start_index;
      range1.num_users = std::min(num_users, n);
      Range range2;
      range2.start_index = start_index + range1.num_users;
      range2.num_users = num_users - range1.num_users;
      return std::make_pair(range1, range2);
    }

    // Returns a new range where the first n values are skipped. If the size of the range is smaller
    // than n, then returns an empty range.
    Range SkipN(std::size_t n) const {
      return TakeN(n).second;
    }

    auto CollectProperties() const {
      return smash::Properties(smash::Tombstone<std::uint64_t>(), smash::Tombstone<std::uint64_t>(),
                               start_index, num_users);
    }
  };

  TestUserSet();
  explicit TestUserSet(std::vector<TestUser> in_test_users);

  static TestUserSet CreateNonRandomUserSet(std::uint64_t seed, std::uint64_t num_users,
                                            bool with_keys = true);
  static TestUserSet CreateRandomUserSet(std::uint64_t num_users, bool with_keys = true);

  auto CollectProperties() const {
    return smash::Properties(test_users, address_to_user_index);
  }

  static TestUserSet LoadFromFile(const std::string& file_name);
  TestUserSet TestUserSetFromRange(Range range) const;

  auto begin() {
    return test_users.begin();
  }

  auto end() {
    return test_users.end();
  }

  auto begin() const {
    return test_users.begin();
  }

  auto end() const {
    return test_users.end();
  }

  TestUser& operator[](std::size_t index) {
    return test_users[index];
  }

  const TestUser& operator[](std::size_t index) const {
    return test_users[index];
  }

  const TestUser& operator[](const Address& address) const {
    return GetTestUser(address);
  }

  std::size_t NumUsers() const {
    return test_users.size();
  }

  Range GetRange() const;
  std::vector<EpochNode> GetNodes() const;
  std::vector<crypto::PublicKeys> GetPublicKeys() const;
  bool HasUser(const Address& address) const;
  const TestUser& GetTestUser(const Address& address) const;
  const TestUser& GetTestUser(std::size_t index) const;
  const TestUser& GetRandomTestUser() const;

  std::vector<TestUser> test_users;
  UnorderedMap<HashableAddress, std::size_t> address_to_user_index;
};

}  // namespace somnia