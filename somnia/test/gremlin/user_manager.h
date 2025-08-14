#pragma once

#include "somnia/api/api_client.h"
#include "somnia/test/test_user.h"

namespace somnia::gremlin {

struct UserAccount {
  enum class State { WAITING_FOR_NONCE, READY_TO_EXECUTE };

  UserAccount(const TestUser& test_user);
  void RefreshNonce(api::APIClient& api_client);

  const TestUser user;
  std::uint64_t next_transaction_nonce = 0;
  State state = UserAccount::State::READY_TO_EXECUTE;
};

struct UserManager {
  UserManager(const TestUserSet& user_set);

  UserAccount& GetRandomReadyUser();

private:
  std::vector<UserAccount> user_accounts;
};

}  // namespace somnia::gremlin