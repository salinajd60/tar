#include "somnia/test/gremlin/user_manager.h"
#include "somnia/api/api_client.h"
#include "somnia/lib/common_basic.h"
#include "somnia/test/test_user.h"

namespace somnia::gremlin {

UserAccount::UserAccount(const TestUser& test_user) : user{test_user} {};

void UserAccount::RefreshNonce(api::APIClient& api_client) {
  state = UserAccount::State::WAITING_FOR_NONCE;
  api_client.GetCurrentAccountNonce(user.address, [this](api::RPCResult<std::uint64_t> result) {
    if (result) {
      next_transaction_nonce = *result;
      state = UserAccount::State::READY_TO_EXECUTE;
    } else {
      // The nonce request failed or timed out, we set the user back to ready to execute so the
      // nonce will be re-requested.
      state = UserAccount::State::READY_TO_EXECUTE;
    }
  });
}

UserManager::UserManager(const TestUserSet& user_set) {
  for (const TestUser& user : user_set) {
    user_accounts.emplace_back(user);
  }
}

UserAccount& UserManager::GetRandomReadyUser() {
  RELEASE_ASSERT(!user_accounts.empty());

  // Keep retrying till we get a ready account.
  while (true) {
    const std::size_t index = RandomInteger<std::size_t>(0, user_accounts.size() - 1);
    UserAccount& account = user_accounts[index];
    if (account.state == UserAccount::State::READY_TO_EXECUTE) {
      return account;
    }
  }
}

}  // namespace somnia::gremlin