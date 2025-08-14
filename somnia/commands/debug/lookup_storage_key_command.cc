#include "somnia/commands/debug/lookup_storage_key_command.h"
#include "somnia/history/types.h"
#include "somnia/lib/logging.h"
#include "somnia/node/peer_network_actor.h"
#include "somnia/pbft/pbft_types.h"
#include "somnia/state/block.h"
#include "somnia/storage/storage_database.h"

namespace somnia {
namespace commands {

CLI::App* LookupStorageKeyCommand::Configure(CLI::App& app) {
  auto* cmd =
      app.add_subcommand("lookup-storage-key",
                         "Display the values of the supplied keys stored in the storage database");
  cmd->add_option("--storage-database-path", options.storage_database_path,
                  "Path to the storage database to lookup");
  cmd->add_option("--key", options.keys, "Key type and data seperated by ':'")
      ->delimiter(':')
      ->required();
  cmd->add_flag("--raw", options.raw_output, "Print output in binary format");
  return cmd;
}

int LookupStorageKeyCommand::Execute(const CLI::App* app) {
  StorageDatabase storage_database{options.storage_database_path, {}, true};

  auto get_storage_key = [](const std::string& value, StorageKeyType key_type) {
    if (value.starts_with("0x") && value.length() == 66) {
      return StorageKey::KeyFromHash(key_type, HexToArray<Hash>(value));
    } else if (value.starts_with("0x")) {
      return StorageKey::KeyFromInt(key_type, uint256::FromHexString(value));
    } else {
      return StorageKey::KeyFromInt(key_type, std::stoi(value));
    }
  };

  auto print_storage_data = [&]<typename ValueType>(StorageKey storage_key) {
    if (options.raw_output) {
      std::string output;
      if (storage_database.GetData(storage_key, output)) {
        spdlog::info("{}", output);
      }
    } else {
      ValueType value;
      if (storage_database.GetSmashData(storage_key, value)) {
        spdlog::info("{}", value);
      }
    }
  };

  for (const auto& key : options.keys) {
    if (key[0] == "GENESIS_BLOCK_HASH") {
      print_storage_data.operator()<Hash>(
          StorageKey::SingletonKey(StorageKeyType::GENESIS_BLOCK_HASH));
    } else if (key[0] == "KNOWN_PEERS") {
      print_storage_data.operator()<StoredKnownPeers>(
          StorageKey::SingletonKey(StorageKeyType::KNOWN_PEERS));
    } else if (key[0] == "LATEST_LEDGER_BLOCK_NUMBER") {
      print_storage_data.operator()<LedgerBlockNumber>(
          StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER));
    } else if (key[0] == "LATEST_STARTABLE_LEDGER_BLOCK") {
      print_storage_data.operator()<LedgerBlock>(
          StorageKey::SingletonKey(StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK));
    } else if (key[0] == "SNAPSHOT_BLOB") {
      print_storage_data.operator()<Hash>(get_storage_key(key[1], StorageKeyType::SNAPSHOT_BLOB));
    } else if (key[0] == "GENESIS_SNAPSHOT_BLOB") {
      print_storage_data.operator()<Hash>(
          get_storage_key(key[1], StorageKeyType::GENESIS_SNAPSHOT_BLOB));
    } else if (key[0] == "DATA_CHAIN_BLOCK") {
      print_storage_data.operator()<DataChain::BlockView>(
          get_storage_key(key[1], StorageKeyType::DATA_CHAIN_BLOCK));
    } else if (key[0] == "PROTOCOL_LEDGER_BLOCK_BY_HASH") {
      print_storage_data.operator()<LedgerBlock>(
          get_storage_key(key[1], StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH));
    } else if (key[0] == "LEDGER_BLOCK_HASH_BY_NUMBER") {
      print_storage_data.operator()<Hash>(
          get_storage_key(key[1], StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER));
    } else if (key[0] == "PBFT_PERSISTENT_STATE") {
      print_storage_data.operator()<std::string>(
          get_storage_key(key[1], StorageKeyType::PBFT_PERSISTENT_STATE));
    } else if (key[0] == "STARTED_DATA_CHAIN_EPOCH") {
      print_storage_data.operator()<bool>(
          get_storage_key(key[1], StorageKeyType::STARTED_DATA_CHAIN_EPOCH));
    } else if (key[0] == "STARTED_PEER_DATA_CHAINS") {
      print_storage_data.operator()<bool>(
          get_storage_key(key[1], StorageKeyType::STARTED_PEER_DATA_CHAINS));
    } else if (key[0] == "PBFT_FINALISED_NETWORK_RECEIPT") {
      print_storage_data.operator()<pbft::FinalisedNetworkReceipt>(
          get_storage_key(key[1], StorageKeyType::PBFT_FINALISED_NETWORK_RECEIPT));
    } else if (key[0] == "PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH") {
      print_storage_data.operator()<Hash>(get_storage_key(
          key[1], StorageKeyType::PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH));
    } else if (key[0] == "HISTORICAL_BLOCKS") {
      print_storage_data.operator()<history::HistoricalLedgerBlock>(
          get_storage_key(key[1], StorageKeyType::HISTORICAL_BLOCKS));
    } else if (key[0] == "HISTORICAL_TRANSACTION_BUNDLE_POINTERS") {
      print_storage_data.operator()<history::HistoricalTransactionBundlePointer>(
          get_storage_key(key[1], StorageKeyType::HISTORICAL_TRANSACTION_BUNDLE_POINTERS));
    } else if (key[0] == "UNTRUSTED_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH") {
      print_storage_data.operator()<Hash>(get_storage_key(
          key[1], StorageKeyType::UNTRUSTED_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH));
    } else if (key[0] == "HISTORICAL_BLOOM_FILTER") {
      print_storage_data.operator()<history::LogBloomFilter::BlockRangeBloomFilter>(
          get_storage_key(key[1], StorageKeyType::HISTORICAL_BLOOM_FILTER));
    } else if (key[0] == "HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK") {
      print_storage_data.operator()<LedgerBlockNumber>(get_storage_key(
          key[1], StorageKeyType::HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK));
    } else {
      spdlog::error("Invalid key type {}", key[0]);
    }
  }

  return 0;
}

}  // namespace commands
}  // namespace somnia