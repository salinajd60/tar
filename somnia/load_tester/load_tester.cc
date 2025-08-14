#include "somnia/load_tester/load_tester.h"

#include "somnia/load_tester/load_tester_worker.h"

namespace somnia {

LoadTester::LoadTester(Parameters in_parameters, TransactionGenerator& transaction_generator,
                       const TestUserSet& receiver_user_set, const TestUserSet& sender_user_set) {
  std::uint64_t num_transactions_per_second_per_worker =
      (in_parameters.num_transactions_per_second + in_parameters.num_workers - 1) /
      in_parameters.num_workers;

  // As workers run on concurrent threads, sender user accounts must not overlap between workers
  // to avoid race conditions on transactions being sent from the same address. This is to
  // maintain client state consistency for purposes such as transaction nonces and merkle
  // verification.
  auto worker_sender_ranges = sender_user_set.GetRange().Split(in_parameters.num_workers);
  for (std::size_t i = 0; i < in_parameters.num_workers; i++) {
    // Create the worker.
    Worker::Parameters parameters;
    parameters.chain_parameters = in_parameters.chain_parameters;
    parameters.num_transactions_per_second = num_transactions_per_second_per_worker;
    parameters.rpc_websocket_url = in_parameters.rpc_websocket_url;
    parameters.use_bls_flow = in_parameters.use_bls_flow;
    workers.emplace_back(
        std::make_unique<Worker>(parameters, transaction_generator, receiver_user_set,
                                 sender_user_set.TestUserSetFromRange(worker_sender_ranges[i])));
  }
}

LoadTester::~LoadTester() = default;

bool LoadTester::HasStarted() const {
  return started;
}

std::size_t LoadTester::GetNumSuccessfullyExecutedTransactions() const {
  // Count the number of successful transactions across all workers.
  std::size_t total_successful_transactions = 0;
  for (const auto& worker : workers) {
    total_successful_transactions += worker->GetNumSuccessfullyExecutedTransactions();
  }
  return total_successful_transactions;
}

void LoadTester::Start() {
  RELEASE_ASSERT(!started);
  spdlog::info("Starting load tester");
  started = true;

  // Start each worker.
  for (auto& worker : workers) {
    worker->Start();
  }
}

}  // namespace somnia