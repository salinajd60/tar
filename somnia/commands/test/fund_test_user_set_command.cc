#include "somnia/commands/test/fund_test_user_set_command.h"
#include "somnia/api/api_client.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/state/transaction_encoding.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* FundTestUserSetCommand::Configure(CLI::App& app) {
  auto* cmd =
      app.add_subcommand("fund-test-user-set", "Fund a test user set using a single wallet");

  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url, "The RPC url to connect to.");
  cmd->add_option("--wallet-keys-path", options.wallet_keys_path,
                  "The path to the private keys of the funding wallet.");
  cmd->add_option("--test-user-set-path", options.test_user_set_path,
                  "The path to the user set to read the accounts from.");
  cmd->add_option("--value-per-account", options.value_per_account,
                  "The approximate number of tokens to send to each account. This command retries "
                  "transactions so it could fund more.");
  cmd->add_option("--account-start-index", options.account_start_index,
                  "The account index to start from.");
  cmd->add_option("--num-accounts", options.num_accounts, "The number of accounts to fund.");
  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

int FundTestUserSetCommand::Execute(const CLI::App* app) {
  // Load the test user set.
  TestUserSet test_user_set = TestUserSet::LoadFromFile(options.test_user_set_path);

  // Load the wallet to fund the accounts.
  crypto::PrivateKeys wallet_private_keys =
      crypto::KeyFile::CreateFromFile(options.wallet_keys_path).GetPrivateKeys();

  // Create the production chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Create an API client to send the transactions.
  event_loop::EventLoop event_loop{"client"};
  api::APIClientParameters api_client_parameters;
  api::APIClient api_client{api_client_parameters, event_loop, options.rpc_websocket_url};

  // Parse the value per account.
  uint256 value_per_account = json::Quantity<uint256>::FromQuantityHex(options.value_per_account);

  // Get the initial nonce for the funding wallet.
  auto nonce_result = api_client.BlockingRunRequest<api::APITransactionCountRPCHandler>(
      {wallet_private_keys.GetAddress(), api::BlockLabel::LatestBlockLabel()});
  if (!nonce_result) {
    spdlog::error("Failed to get initial nonce: {}", nonce_result.error().error);
    return 1;
  }
  std::uint64_t current_nonce = *nonce_result;
  spdlog::info("Starting nonce for funding wallet {}: {}", wallet_private_keys.GetAddress(),
               current_nonce);

  // Keep track of the pending transactions to the account being funded.
  UnorderedMap<HashableHash, Address> pending_transactions;

  // Keep track of the accounts to still fund.
  UnorderedSet<HashableAddress> accounts_to_fund;
  for (std::size_t i = options.account_start_index;
       i < options.num_accounts && i < test_user_set.NumUsers(); i++) {
    accounts_to_fund.emplace(test_user_set[i].address);
  }

  // Keep track of the accounts with an in-flight transaction.
  UnorderedSet<HashableAddress> accounts_with_inflight_transaction;

  // Subscribe to all transactions from the funding wallet, so we know when transactions succeeded.
  api::APIFinishedTransactionsSubscriptionHandler::Parameters subscription_parameters;
  subscription_parameters.transaction_senders = {wallet_private_keys.GetAddress()};
  api_client.CreateTransactionSubscription(
      "somnia_finishedTransactions", subscription_parameters, [](auto) {},
      [&](api::APIFinishedTransactionsSubscriptionHandler::Event transaction_event) {
        // Look up the pending transaction.
        if (!pending_transactions.contains(transaction_event.transaction_id)) {
          spdlog::warn("Received unexpected transaction {}", transaction_event.transaction_id);
          return;
        }
        Address user_address = pending_transactions.at(transaction_event.transaction_id);

        spdlog::info("Transaction {} to fund {} finished with {}", transaction_event.transaction_id,
                     user_address, transaction_event.transaction_status);

        if (transaction_event.transaction_status == TransactionStatus::SUCCESS) {
          // This transaction succeeded. Remove it from the list of accounts to fund.
          accounts_to_fund.erase(user_address);
        } else {
          // This transaction failed.
          accounts_with_inflight_transaction.erase(user_address);
        }

        // Remove the pending transaction.
        pending_transactions.erase(transaction_event.transaction_id);
      });

  // Then drain the accounts to fund, moving the iterator each time to wrap around the set.
  while (!accounts_to_fund.empty()) {
    // Find an account without an in-flight transaction.
    Optional<Address> user_address;
    for (const auto& address : accounts_to_fund) {
      if (!accounts_with_inflight_transaction.contains(address)) {
        user_address = address.address;
        break;
      }
    }

    if (!user_address) {
      // All accounts have an in-flight transaction. Just run the socket.
      event_loop.BlockingRunEventForTime(std::chrono::milliseconds(100));
      continue;
    }

    spdlog::info("Funding {} with {} tokens.", *user_address, value_per_account);

    // Create a transaction to send the funds.
    TransactionView transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.from = wallet_private_keys.GetAddress();
    transaction.to = *user_address;
    transaction.value = value_per_account;
    // Use the fetched and incremented nonce.
    transaction.nonce = current_nonce++;
    // Have a high enough limit to cover the creation of a new account.
    transaction.execution_gas_limit = 50000;

    // Encode and sign the transaction.
    static thread_local std::vector<std::uint8_t> encoded_transaction_bundle;
    TransactionBundleEncoder::EncodeAndSignSingleTransaction(
        chain_parameters, transaction, wallet_private_keys.GetECDSAPrivateKey(),
        encoded_transaction_bundle);

    // Get the transaction ID.
    TransactionId transaction_id =
        TransactionBundleDecoder::GetSingleTransactionId(encoded_transaction_bundle);

    // Add this as a pending transaction.
    pending_transactions.emplace(transaction_id, *user_address);
    accounts_with_inflight_transaction.emplace(*user_address);

    // And send it.
    api_client.SubmitNonBatchedTransaction(
        encoded_transaction_bundle, [&, transaction_id, user_address](auto response) {
          if (!response) {
            spdlog::error("Failed to fund account {}: {}", user_address, response.error().error);
            pending_transactions.erase(transaction_id);
            accounts_with_inflight_transaction.erase(*user_address);
          }
        });

    // Tick the event loop for 10ms between sending transactions, to allow the socket to
    // comfortably process the requests.
    event_loop.BlockingRunEventForTime(std::chrono::milliseconds(10));
  }

  spdlog::info("All accounts successfully funded.");
  return 0;
}

}  // namespace commands
}  // namespace somnia
