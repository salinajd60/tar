#pragma once

#include "somnia/contracts/contract_loader.h"
#include "somnia/genesis/genesis_block_generator.h"
#include "somnia/genesis/genesis_state.h"
#include "somnia/lib/common_basic.h"
#include "somnia/state/transaction.h"
#include "somnia/test/test_user.h"
#include <array>

namespace somnia {

struct TransactionGenerator {
  virtual ~TransactionGenerator() = default;

  virtual void ApplyGenesisState(const TestUserSet& user_set,
                                 GenesisBlockGenerator& genesis_block_generator) = 0;
  // The caller must set the transaction nonce appropriately.
  virtual TransactionOwned CreateRandomTransaction(const TestUserSet& receiver_user_set,
                                                   const TestUserSet& sender_user_set) = 0;
};

}  // namespace somnia