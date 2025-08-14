#include "somnia/test/test_user.h"

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

namespace somnia {

inline uint256 RandomStake() {
  // Limit variation such that there's no set of four stakes in which one makes up
  // more than a third of the total. (This is a crude way to support varied testing
  // of "faulty" nodes, without accidentally making one which has f + 1 votes and
  // breaks the central assumption of PBFT.)
  uint256 common_stake = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t variable_stake;
  GenerateRandomBytes({reinterpret_cast<std::uint8_t*>(&variable_stake), sizeof(variable_stake)});
  return common_stake + variable_stake / 2;
}

inline uint256 NonRandomStake(std::uint64_t seed) {
  // Limit variation as in RandomStake.
  uint256 common_stake = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t variable_stake;
  GenerateNonRandomBytes(
      seed, {reinterpret_cast<std::uint8_t*>(&variable_stake), sizeof(variable_stake)});
  return common_stake + variable_stake / 2;
}

TestUser TestUser::CreateRandomUser(bool with_keys) {
  if (with_keys) {
    crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateRandomKeys();
    crypto::PublicKeys public_keys = private_keys.GetPublicKeys();
    return TestUser{public_keys.GetAddress(), RandomStake(), private_keys, public_keys,
                    private_keys.CreateProofOfPossession()};
  } else {
    return TestUser{RandomAddress(), RandomStake()};
  }
}

TestUser TestUser::CreateNonRandomUser(std::uint64_t seed, bool with_keys) {
  if (with_keys) {
    crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateNonRandomKeys(seed);
    crypto::PublicKeys public_keys = private_keys.GetPublicKeys();
    return TestUser{public_keys.GetAddress(), NonRandomStake(seed), private_keys, public_keys,
                    private_keys.CreateProofOfPossession()};
  } else {
    return TestUser{NonRandomAddress(seed), NonRandomStake(seed)};
  }
}

std::vector<TestUser> TestUser::CreateRandomUsers(std::size_t num, bool with_keys) {
  // Run the generation over a background sharded executor.
  std::vector<TestUser> users;
  users.resize(num);
  BackgroundShardedExecutor background_executor{"test_user", std::thread::hardware_concurrency()};
  background_executor.ParallelForEachIndex(0, num, [&](std::size_t from, std::size_t to) {
    for (std::size_t i = from; i < to; i++) {
      users[i] = CreateRandomUser(with_keys);
    }
  });
  return users;
}

std::vector<TestUser> TestUser::CreateNonRandomUsers(std::uint64_t seed, std::size_t num,
                                                     bool with_keys) {
  std::vector<TestUser> users;
  users.resize(num);

  // Generate the seeds for each user.
  std::mt19937_64 generator(seed);
  std::uniform_int_distribution<std::uint64_t> distribution;
  std::vector<std::uint64_t> seeds;
  seeds.resize(num);
  for (std::size_t i = 0; i < num; i++) {
    seeds[i] = distribution(generator);
  }

  // Then generate the actual keys based on these seeds.
  BackgroundShardedExecutor background_executor{"test_user", std::thread::hardware_concurrency()};
  background_executor.ParallelForEachIndex(0, num, [&](std::size_t from, std::size_t to) {
    for (std::size_t i = from; i < to; i++) {
      users[i] = CreateNonRandomUser(seeds[i], with_keys);
    }
  });

  // Remove any duplicate accounts.
  UnorderedSet<HashableAddress> used_accounts;
  for (auto it = users.begin(); it != users.end();) {
    if (used_accounts.count(it->address)) {
      // This is a duplicate user. Remove it.
      it = users.erase(it);
    } else {
      // This is not a duplicate.
      used_accounts.emplace(it->address);
      ++it;
    }
  }

  // And add more accounts until there are no duplicates.
  while (users.size() != num) {
    std::uint64_t user_seed = distribution(generator);
    TestUser user = CreateNonRandomUser(user_seed, with_keys);
    if (used_accounts.count(user.address)) {
      // This account also exists. Try again.
      continue;
    } else {
      // This is a new account.
      used_accounts.emplace(user.address);
      users.emplace_back(user);
    }
  }

  return users;
}

TestUserSet::TestUserSet() : TestUserSet(std::vector<TestUser>{}) {}

TestUserSet::TestUserSet(std::vector<TestUser> in_test_users) {
  test_users = in_test_users;
  for (std::size_t i = 0; i < test_users.size(); i++) {
    address_to_user_index[test_users[i].address] = i;
  }

  // Assert that user addresses must be unique.
  RELEASE_ASSERT(test_users.size() == address_to_user_index.size());
}

TestUserSet TestUserSet::CreateNonRandomUserSet(std::uint64_t seed, std::uint64_t num_users,
                                                bool with_keys) {
  return TestUserSet(TestUser::CreateNonRandomUsers(seed, num_users, with_keys));
}

TestUserSet TestUserSet::CreateRandomUserSet(std::uint64_t num_users, bool with_keys) {
  return TestUserSet(TestUser::CreateRandomUsers(num_users, with_keys));
}

TestUserSet TestUserSet::LoadFromFile(const std::string& file_name) {
  std::vector<std::uint8_t> buffer;
  ReadBinaryFile(file_name, buffer);

  TestUserSet test_user_set{{}};
  bool result = smash::DeserialiseFromBuffer(buffer, test_user_set);
  RELEASE_ASSERT(result);
  spdlog::info("Loaded {} accounts from {}.", test_user_set.NumUsers(), file_name);
  return test_user_set;
}

TestUserSet TestUserSet::TestUserSetFromRange(Range range) const {
  RELEASE_ASSERT(range.start_index + range.num_users <= test_users.size());
  return TestUserSet({test_users.begin() + range.start_index,
                      test_users.begin() + range.start_index + range.num_users});
}

TestUserSet::Range TestUserSet::GetRange() const {
  return {0, NumUsers() - 1};
}

std::vector<EpochNode> TestUserSet::GetNodes() const {
  std::vector<EpochNode> nodes;
  nodes.resize(test_users.size());
  AllocateVotesToNodeCommittee(
      test_users.size(), [&](std::size_t node_index) { return test_users[node_index].stake; },
      [&](std::size_t node_index, std::uint64_t num_votes) {
        RELEASE_ASSERT(test_users[node_index].public_keys);
        nodes[node_index] = {num_votes, *test_users[node_index].public_keys};
      });
  return nodes;
}

std::vector<crypto::PublicKeys> TestUserSet::GetPublicKeys() const {
  std::vector<crypto::PublicKeys> public_keys;
  for (const auto& account : *this) {
    RELEASE_ASSERT(account.public_keys);
    public_keys.emplace_back(*account.public_keys);
  }
  return public_keys;
}

bool TestUserSet::HasUser(const Address& address) const {
  return address_to_user_index.count(address);
}

const TestUser& TestUserSet::GetTestUser(const Address& address) const {
  return test_users[address_to_user_index.at(address)];
}

const TestUser& TestUserSet::GetTestUser(std::size_t index) const {
  return test_users[index];
}

const TestUser& TestUserSet::GetRandomTestUser() const {
  RELEASE_ASSERT(NumUsers() > 0);
  std::size_t index = RandomInteger<std::size_t>(0, NumUsers() - 1);
  return GetTestUser(index);
}

}  // namespace somnia