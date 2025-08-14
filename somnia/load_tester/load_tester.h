#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/test/test_user.h"
#include "somnia/test/transaction_generator.h"

#include <memory>

namespace somnia {

class LoadTester {
public:
  struct Parameters {
    ChainParameters chain_parameters;
    std::size_t num_workers;
    std::size_t num_transactions_per_second;
    std::string rpc_websocket_url;
    bool use_bls_flow = true;
  };

  LoadTester(Parameters in_parameters, TransactionGenerator& transaction_generator,
             const TestUserSet& receiver_user_set, const TestUserSet& sender_user_set);
  ~LoadTester();

  NON_COPYABLE_OR_MOVABLE(LoadTester)

  bool HasStarted() const;
  std::size_t GetNumSuccessfullyExecutedTransactions() const;
  void Start();

private:
  bool started = false;
  std::vector<std::unique_ptr<struct Worker>> workers;
};

}  // namespace somnia