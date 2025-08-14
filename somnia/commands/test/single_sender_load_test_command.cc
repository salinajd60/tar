#include "somnia/commands/test/single_sender_load_test_command.h"
#include "somnia/api/api_client.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/state/transaction_encoding.h"
#include "somnia/test/test_user.h"

namespace somnia {
namespace commands {

CLI::App* SingleSenderLoadTestCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("single-sender-load-test",
                                 "Send a stream of transactions from a single sender");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url, "The RPC url to connect to.");
  cmd->add_option("--wallet-keys-path", options.wallet_keys_path,
                  "The path to the private keys of the funding wallet.");
  cmd->add_option("--approximate-tps", options.approximate_tps,
                  "The approximate TPS to target in the test");
  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

int SingleSenderLoadTestCommand::Execute(const CLI::App* app) {
  // Create the production chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Create an API client to send the transactions.
  event_loop::EventLoop event_loop{"client"};
  api::APIClientParameters api_client_parameters;
  api::APIClient api_client{api_client_parameters, event_loop, options.rpc_websocket_url};

  // Create a fresh account to run the test.
  crypto::PrivateKeys test_keys = crypto::PrivateKeys::GenerateRandomKeys();

  // Fund this account.
  {
    crypto::PrivateKeys funder_keys =
        crypto::KeyFile::CreateFromFile(options.wallet_keys_path).GetPrivateKeys();
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = 0;
    transaction.value = Somi(100000000);
    transaction.from = funder_keys.GetAddress();
    transaction.to = test_keys.GetAddress();
    transaction.execution_gas_limit = 21000;
    EXPECT(api_client.BlockingSendTransaction(chain_parameters, funder_keys.GetECDSAPrivateKey(),
                                              transaction));
  }

  // Start from a zero nonce as it is a fresh account.
  std::uint64_t next_transaction_nonce = 0;

  // Calculate the target send interval.
  MonotonicClock::duration target_interval =
      std::chrono::nanoseconds(1000000000 / options.approximate_tps);

  auto next_send_time = MonotonicClock::now();
  while (true) {
    // Run the event loop until we should next send a transaction.
    do {
      event_loop.NonBlockingRunSingleIteration();
    } while (MonotonicClock::now() < next_send_time);

    // Schedule the next transaction before we spend time working on this one.
    next_send_time = MonotonicClock::now() + target_interval;

    // Create a transaction
    TransactionOwned transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.nonce = next_transaction_nonce++;
    transaction.value = 1;
    transaction.from = test_keys.GetAddress();
    transaction.to = test_keys.GetAddress();
    transaction.execution_gas_limit = 21000;

    // Encode the transaction.
    std::vector<std::uint8_t> output;
    TransactionBundleEncoder::EncodeAndSignSingleTransaction(
        chain_parameters, transaction, test_keys.GetECDSAPrivateKey(), output);

    // Hash the transaction.
    Hash transaction_hash = TransactionBundleDecoder::GetSingleTransactionId(output);
    spdlog::info("sending transaction {} with hash {}", transaction.nonce, transaction_hash);

    // Send the transaction.
    api_client.SubmitNonBatchedTransaction(
        output, [&, nonce = transaction.nonce](api::RPCResult<TransactionId> result) {
          spdlog::info("submitted {} {}", nonce, result);
          if (!result) {
            // Stop the test on any mempool error.
            std::exit(1);
          }
        });
  }

  return 0;
}

}  // namespace commands
}  // namespace somnia