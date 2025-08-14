#include "somnia/commands/debug/dump_storage_database_command.h"

#include "somnia/history/history_reader.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/state/block.h"
#include "somnia/state/transaction.h"
#include "somnia/storage/storage_database.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* DumpStorageDatabaseCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("dump-storage-database",
                                 "Print out information stored in a storage database");

  cmd->add_option("--storage-database-path", options.storage_database_path,
                  "The path to the storage database to dump the data from");
  cmd->add_option("--include-transactions", options.include_transactions,
                  "If true transactions will be dumped along with blocks");
  cmd->add_option("--minimum-block-number", options.minimum_block_number,
                  "Only dump blocks >= this number");
  cmd->add_option("--maximum-block-number", options.maximum_block_number,
                  "Only dump blocks <= this number");

  return cmd;
}

int DumpStorageDatabaseCommand::Execute(const CLI::App* app) {
  // Disable log formatting so that the output can be diffed.
  DisableLogFormatting();

  // Create the production chain parameters.
  ChainParameters chain_parameters;
  ChainParametersLoader::ApplyTestnetChainParameters(chain_parameters);

  // Load the storage database in read-only mode.
  StorageDatabase storage_database{options.storage_database_path, {}, true};

  // Create a history reader.
  history::HistoryReader history_reader{chain_parameters, storage_database};

  // Get the latest ledger block.
  Optional<LedgerBlockNumber> latest_ledger_block =
      storage_database.GetSmashData<LedgerBlockNumber>(
          StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER));

  // Print each block.
  for (LedgerBlockNumber ledger_block_number = options.minimum_block_number;
       ledger_block_number <= latest_ledger_block.value_or(0) &&
       ledger_block_number <= options.maximum_block_number;
       ledger_block_number++) {
    // Lookup the block hash.
    Result<Hash> block_hash = history_reader.LoadBlockHashFromNumber(ledger_block_number);
    if (!block_hash) {
      spdlog::warn("LEDGER_BLOCK_HASH_BY_NUMBER entry missing for block {}", ledger_block_number);
      continue;
    }

    // Lookup the block.
    Result<history::HistoricalLedgerBlock> block =
        history_reader.LoadLedgerBlockFromHash(*block_hash);
    if (!block) {
      spdlog::warn("HISTORICAL_BLOCKS entry missing for block {} hash {}", ledger_block_number,
                   *block_hash);
      continue;
    }

    // Print the block.
    spdlog::info("Block {} with {} transaction bundles: {}", ledger_block_number,
                 block->transaction_bundles.size(), block->ledger_block);

    if (options.include_transactions) {
      // Print all of the transactions in the block.
      block->ForEachTransaction(
          chain_parameters,
          [](const history::HistoricalTransactionBundle& bundle,
             const TransactionId& transaction_id, const TransactionView& transaction,
             const history::HistoricalTransactionReceipt& transaction_receipt) {
            spdlog::info("\tTransaction bundle {}", bundle);
            spdlog::info("\t\tEncoded bundle: {}", bundle.encoded_transaction_bundle);
            spdlog::info("\t\tTransaction id: {}", transaction_id);
            spdlog::info("\t\tTransaction: {}", transaction);
            spdlog::info("\t\tTransaction receipt: {}", transaction_receipt);
          });
    }
  }

  // Print the latest ledger block.
  spdlog::info("Latest ledger block number: {}", latest_ledger_block);

  return 0;
}

}  // namespace commands
}  // namespace somnia
