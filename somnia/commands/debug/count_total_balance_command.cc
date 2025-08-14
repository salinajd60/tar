#include "somnia/commands/debug/count_total_balance_command.h"
#include "somnia/api/api_client.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/api/api_encoding.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/api/handlers/eth_api_types.h"
#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/enum.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/int256.h"
#include "somnia/node/node.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/block.h"
#include "somnia/state/execution_state.h"
#include "somnia/storage/storage_database.h"
#include "somnia/storage/storage_key.h"
#include "somnia/test/common.h"
#include "somnia/transport/metrics_server.h"
#include "somnia/transport/peer_network.h"

#include <thread>
#include <variant>

namespace somnia {
namespace commands {

CLI::App* CountTotalBalanceCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand(
      "count-total-balance",
      "Iterates all accounts in a snapshot and counts the total circulation of balance");

  cmd->add_option(
         "--block-hash", options.block_hash,
         "The block containing the snapshot to check. This must be the final block in an epoch.")
      ->required();

  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

int CountTotalBalanceCommand::Execute(const CLI::App* app) {
  // Load chain parameters from CLI.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Disable direct I/O on the account database for faster iteration.
  chain_parameters.local_parameters.world_state_local_parameters.account_state_parameters
      .use_direct_io = false;

  // Create a fresh storage database.
  StorageDatabase storage_database{
      fmt::format("/tmp/temporary_storage"),
      {chain_parameters.protocol_parameters.storage_database_protocol_parameters,
       chain_parameters.local_parameters.storage_database_local_parameters}};

  // Enable protocol sharing so that we can wait for the snapshot to load below, although we don't
  // actually peer with anyone.
  struct MockMessageSender : StorageDatabaseProtocolSharingMessageSender {
    void SendMessageToPeer(ProtocolOutgoingRouter&, const Address&,
                           const StorageDatabaseProtocolSharingMessage&) override {}
    void SendMessageToPeers(ProtocolOutgoingRouter&, const std::vector<Address>&,
                            const StorageDatabaseProtocolSharingMessage&) override {}
    void BroadcastMessageToAllPeers(ProtocolOutgoingRouter&,
                                    const StorageDatabaseProtocolSharingMessage&) override {}
  };
  MockedPeerNetworkTransport mock_network;
  MockMessageSender mock_sender;
  storage_database.SetupProtocolSharing(ZeroAddress(), mock_network, mock_sender);

  // Add a validator for the keys which we are wanting to load. We don't validate the archives
  // as this command trusts that source.
  UntrustedStorageDatabaseValidator untrusted_validator;
  ForEachEnum<StorageKeyType>([&](StorageKeyType storage_key_type) {
    storage_database.AddValidator(storage_key_type, untrusted_validator);
  });

  // Load the block hash containing the snapshot we are loading.
  Hash block_hash = HexToArray<Hash>(options.block_hash);

  // Load the storage archive for the snapshot data for the passed in block hash.
  storage_database.RequestStorageArchive("snapshot", block_hash);

  // Wait for the block to be downloaded.
  LedgerBlock block;
  while (true) {
    if (storage_database.GetNumStorageArchiveRequestFailures() > 0) {
      spdlog::fatal("Failed to download storage archive for snapshot/{}", block_hash);
    }

    if (storage_database.GetSmashData(
            StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, block_hash),
            block)) {
      spdlog::info("Downloaded block {}", block);
      break;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }

  // Wait for the block's snapshot to be loaded into the storage database.
  RELEASE_ASSERT(block.execution_block.state_snapshot_block_number ==
                 block.consensus_block.block_number);
  while (!WorldState::EnsureDataForSnapshot(storage_database,
                                            block.execution_block.execution_state_snapshot)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  spdlog::info("State snapshot loaded.");

  // Then load the state snapshot on this block.
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  world_state.LoadSnapshot(storage_database, block.execution_block.execution_state_snapshot);

  // Then iterate through all keys in the account state. This can double call addresses, but will
  // call each address at least once. We therefore need to keep track of which address we have
  // already counted. We can do this by keeping a bitset of seen accounts, keyed by the account's
  // account ID, which is an index from zero.
  std::uint64_t total_num_accounts =
      EXPECT(world_state_modifier.singleton_state.GetReference({}))->GetNewAccountId();
  spdlog::info("Iterating through {} accounts.", total_num_accounts);
  Bitset seen_accounts{total_num_accounts};
  std::uint64_t num_seen_accounts = 0;
  uint256 total_balance = 0;
  world_state.account_state.ForEachKey([&](const Address& address) {
    // Look up the account state, which must exist.
    ExecutionAccountState account_state =
        world_state.account_state.GetWithoutModifyingDatabase(address).value_checked();

    // See if we have already processed this account.
    RELEASE_ASSERT(account_state.account_id < total_num_accounts);
    if (seen_accounts.IsSet(account_state.account_id)) {
      return;
    }

    // This is a new account.
    seen_accounts.Set(account_state.account_id, true);
    num_seen_accounts++;
    total_balance += account_state.GetBalance();

    if (num_seen_accounts % 100000 == 0) {
      spdlog::info("Processed {} out of {} accounts.", num_seen_accounts, total_num_accounts);
    }
  });

  spdlog::info("Total balance across all accounts: {}", total_balance);
  return 0;
}

}  // namespace commands
}  // namespace somnia