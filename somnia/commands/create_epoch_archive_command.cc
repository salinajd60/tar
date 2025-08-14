#include "somnia/commands/create_epoch_archive_command.h"

#include "somnia/state/block.h"
#include "somnia/state/execution_state.h"
#include "somnia/storage/storage_database.h"
#include "somnia/test/test_user.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* CreateEpochArchiveCommand::Configure(CLI::App& app) {
  auto* cmd =
      app.add_subcommand("create-epoch-archives", "Create a storage archive for a set of epochs");

  cmd->add_option("--storage-database-path", options.storage_database_path,
                  "The path to the storage database to dump the data from");
  cmd->add_option("--output-path", options.output_path,
                  "The directory to output the epoch archives.");
  cmd->add_option("--minimum-epoch-number", options.min_epoch_number,
                  "Only archive epochs >= this number");
  cmd->add_option("--maximum-epoch-number", options.max_epoch_number,
                  "Only archive epochs <= this number");
  cmd->add_option("--maximum-archives-created", options.max_archives_created,
                  "Only create this many epoch archives");

  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd);

  return cmd;
}

int CreateEpochArchiveCommand::Execute(const CLI::App* app) {
  // Load the chain parameters.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Load the storage database in read-only mode.
  StorageDatabase storage_database{options.storage_database_path, {}, true};

  // For each epoch, we create two archives:
  //
  // 1. The snapshot archive. This is all required SNAPSHOT_BLOB data to load the snapshot included
  //    in the epoch's final ledger block. This is keyed by the final ledger block hash which
  //    contains the snapshot. We also generate a snapshot archive for the genesis block, including
  //    the GENESIS_SNAPSHOT_BLOB entries.
  //
  // 2. The replay archive. This is all required PBFT and data chain data required to replay this
  //    epoch. This is keyed by the ledger block hash of the block _before_ this epoch starts (so
  //    the final block of the previous epoch). This is done such that we can follow on from one
  //    epoch to the next, and fully replay the chain without requesting any data from the network
  //    itself.
  //
  // Create the directories for these archives.
  CreateDirectoryIfNotExists(fmt::format("{}/snapshot", options.output_path));
  CreateDirectoryIfNotExists(fmt::format("{}/replay", options.output_path));

  for (EpochNumber epoch_number = options.min_epoch_number;
       epoch_number <= options.max_epoch_number; ++epoch_number) {
    // Try and create the snapshot archive for the genesis block.
    if (epoch_number == 0 && !CreateSnapshotArchive(chain_parameters, storage_database, 0)) {
      break;
    }

    // Try and create the snapshot archive for the final block in this epoch, if this epoch is a
    // configured startup epoch.
    if (epoch_number % chain_parameters.local_parameters.fresh_startup_epoch_interval == 0) {
      if (!CreateSnapshotArchive(
              chain_parameters, storage_database,
              chain_parameters.protocol_parameters.GetLastBlockInEpoch(epoch_number))) {
        break;
      }
    } else {
      spdlog::info("Skipping snapshot archive for epoch {} as it is not a fresh startup epoch.",
                   epoch_number);
    }

    // Try and create the replay archive for this epoch.
    if (!CreateReplayArchive(chain_parameters, storage_database, epoch_number)) {
      break;
    }

    if (archives_created >= options.max_archives_created) {
      spdlog::info("Reached maximum number of archives to create ({}). Stopping.",
                   options.max_archives_created);
      break;
    }
  }

  return 0;
}

bool CreateEpochArchiveCommand::CreateSnapshotArchive(const ChainParameters& chain_parameters,
                                                      StorageDatabase& storage_database,
                                                      LedgerBlockNumber ledger_block_number) {
  // Load the ledger block hash.
  Hash ledger_block_hash;
  if (!storage_database.GetSmashData(
          StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, ledger_block_number),
          ledger_block_hash)) {
    spdlog::info("Failed to locally find ledger block hash {}.", ledger_block_number);
    return false;
  }

  // Calculate the output path of the snapshot archive.
  std::string storage_archive_path =
      fmt::format("{}/snapshot/{}.bin", options.output_path, ledger_block_hash);

  if (PathExists(storage_archive_path)) {
    spdlog::debug("Skipping snapshot archive {} due to present archive file {}",
                  ledger_block_number, storage_archive_path);
    return true;
  }

  // We allow the caller to leave empty marker files if they want to skip a block. This lets
  // a process mark when an archive has been uploaded, and avoid generating and uploading it
  // again.
  std::string marker_file_path = fmt::format("{}.skip", storage_archive_path);
  if (PathExists(marker_file_path)) {
    spdlog::debug("Skipping snapshot archive {} due to present marker file {}", ledger_block_number,
                  marker_file_path);
    return true;
  }

  // Load the ledger block.
  LedgerBlock ledger_block;
  if (!storage_database.GetSmashData(
          StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, ledger_block_hash),
          ledger_block)) {
    spdlog::info("Failed to locally find ledger block {}  {}.", ledger_block_number,
                 ledger_block_hash);
    return false;
  }

  // Add the starting block into the archive.
  std::vector<StorageKey> archive_storage_keys;
  archive_storage_keys.emplace_back(
      StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, ledger_block_hash));

  // This must be a block which contains a snapshot.
  RELEASE_ASSERT(ledger_block.execution_block.state_snapshot_block_number ==
                 ledger_block.consensus_block.block_number);

  // Include the snapshot blobs in the archive.
  std::vector<Hash> accessed_snapshot_blobs;
  spdlog::info("Adding state snapshot from block {}", ledger_block.consensus_block.block_number);
  if (!WorldState::EnsureDataForSnapshot(storage_database,
                                         ledger_block.execution_block.execution_state_snapshot,
                                         accessed_snapshot_blobs)) {
    spdlog::error("Failed to load execution snapshot {}.",
                  ledger_block.execution_block.execution_state_snapshot);
    return false;
  }
  for (const Hash& snapshot_blob : accessed_snapshot_blobs) {
    archive_storage_keys.emplace_back(
        StorageKey::KeyFromHash(StorageKeyType::SNAPSHOT_BLOB, snapshot_blob));
  }
  if (ledger_block_number == 0) {
    // This is the genesis block. Include the GENESIS_SNAPSHOT_BLOB entries, which are simply copies
    // of the SNAPSHOT_BLOB entries.
    for (const Hash& snapshot_blob : accessed_snapshot_blobs) {
      archive_storage_keys.emplace_back(
          StorageKey::KeyFromHash(StorageKeyType::GENESIS_SNAPSHOT_BLOB, snapshot_blob));
    }
  }

  // We must  add the previous `ledger_block_commit_delay` blocks in the snapshot, to allow
  // a node to replay from this block.
  // We skip this step when snapshotting the genesis block.
  if (ledger_block_number != 0) {
    for (LedgerBlockNumber block_number = ledger_block_number - 1; block_number >=
         ledger_block_number - chain_parameters.protocol_parameters.ledger_block_commit_delay;
         --block_number) {
      Hash commitment_block_hash;
      if (!storage_database.GetSmashData(
              StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, block_number),
              commitment_block_hash)) {
        spdlog::info("Failed to locally find ledger block hash {}.",
                     ledger_block.ledger_block_hash);
        return false;
      }
      archive_storage_keys.emplace_back(StorageKey::KeyFromHash(
          StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH, commitment_block_hash));
    }
  }

  // Save this as a storage archive into a temporary file.
  std::string temporary_path = fmt::format("{}/archive.bin", CreateTemporaryDirectory());
  bool result =
      storage_database.CreateStorageArchive(std::move(archive_storage_keys), temporary_path);
  if (!result) {
    spdlog::error("Failed to create snapshot archive for block {}.", ledger_block_number);
    return false;
  }

  // Then move the file to the output path.
  CreateDirectoryIfNotExists(options.output_path);
  MoveFile(temporary_path, storage_archive_path);
  spdlog::info("Saved snapshot archive for block {} to {} with {} bytes.", ledger_block_number,
               storage_archive_path, FileSize(storage_archive_path));
  return true;
}

bool CreateEpochArchiveCommand::CreateReplayArchive(const ChainParameters& chain_parameters,
                                                    StorageDatabase& storage_database,
                                                    EpochNumber epoch_number) {
  // Load the ledger block hash of the block just before this epoch starts, or the genesis block if
  // this is the first epoch.
  LedgerBlockNumber block_number_before_epoch = 0;
  if (epoch_number > 0) {
    block_number_before_epoch =
        chain_parameters.protocol_parameters.GetLastBlockInEpoch(epoch_number - 1);
  }
  Hash ledger_block_hash_before_epoch;
  if (!storage_database.GetSmashData(
          StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                                 block_number_before_epoch),
          ledger_block_hash_before_epoch)) {
    spdlog::info("Failed to locally find ledger block hash {}.", ledger_block_hash_before_epoch);
    return false;
  }

  // Calculate the output path of the replay archive, which is the hash of the block just before the
  // epoch starts (or the hash of the genesis block, if it exists).
  std::string replay_archive_path =
      fmt::format("{}/replay/{}.bin", options.output_path, ledger_block_hash_before_epoch);

  if (PathExists(replay_archive_path)) {
    spdlog::info("Skipping replay archive {} due to present archive file {}", epoch_number,
                 replay_archive_path);
    return true;
  }

  // We allow the caller to leave empty marker files if they want to skip an epoch. This lets
  // a process mark when an archive has been uploaded, and avoid generating and uploading it
  // again.
  std::string marker_file_path = fmt::format("{}.skip", replay_archive_path);
  if (PathExists(marker_file_path)) {
    spdlog::debug("Skipping replay archive {} due to present marker file {}", epoch_number,
                  marker_file_path);
    return true;
  }

  // Try and load the finalised PBFT network receipt for this epoch. This contains all PBFT
  // information required to replay the epoch.
  Hash finalised_network_receipt_hash;
  if (!storage_database.GetSmashData(
          StorageKey::KeyFromInt(
              StorageKeyType::PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH, epoch_number),
          finalised_network_receipt_hash)) {
    // This epoch has not been finalised. Stop.
    spdlog::info("Stopping due to missing epoch {}", epoch_number);
    return false;
  }
  spdlog::info("Building replay archive for epoch {}", epoch_number);

  // Add the finalised network receipt to the archive.
  std::vector<StorageKey> archive_storage_keys;
  archive_storage_keys.emplace_back(StorageKey::KeyFromHash(
      StorageKeyType::PBFT_FINALISED_NETWORK_RECEIPT, finalised_network_receipt_hash));

  // Then load each block in the epoch, and include any referenced data chain blocks.
  LedgerBlockNumber first_block_number =
      chain_parameters.protocol_parameters.GetBlockNumberFromIndexInEpoch(epoch_number, 0);
  LedgerBlockNumber last_block_number =
      chain_parameters.protocol_parameters.GetLastBlockInEpoch(epoch_number);
  for (LedgerBlockNumber ledger_block_number = first_block_number;
       ledger_block_number <= last_block_number; ledger_block_number++) {
    // Load the ledger block hash.
    Hash ledger_block_hash;
    if (!storage_database.GetSmashData(
            StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                                   ledger_block_number),
            ledger_block_hash)) {
      spdlog::info("Failed to locally find ledger block hash {}. Stopping at epoch {}",
                   ledger_block_number, epoch_number);
      return false;
    }

    // Load the ledger block.
    LedgerBlock ledger_block;
    if (!storage_database.GetSmashData(
            StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH,
                                    ledger_block_hash),
            ledger_block)) {
      spdlog::info("Failed to locally find ledger block {}  {}. Stopping at epoch {}",
                   ledger_block_number, ledger_block_hash, epoch_number);
      return false;
    }

    // Add any data chain blocks that were included in this consensus block.
    for (const Hash& data_chain_block_hash : ledger_block.consensus_block.data_chain_blocks) {
      archive_storage_keys.emplace_back(
          StorageKey::KeyFromHash(StorageKeyType::DATA_CHAIN_BLOCK, data_chain_block_hash));
    }
  }

  // Add an additional entry that lets the user of this archive know which PBFT finalised network
  // receipt to load.
  std::vector<std::pair<StorageKey, StorageValue>> additional_entries;
  additional_entries.emplace_back(
      StorageKey::KeyFromInt(
          StorageKeyType::UNTRUSTED_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH,
          epoch_number),
      StorageValue{ByteSpanToStringView(smash::SerialiseToBuffer(finalised_network_receipt_hash))});

  // Save this as a replay archive into a temporary file.
  std::string temporary_path = fmt::format("{}/archive.bin", CreateTemporaryDirectory());
  bool result = storage_database.CreateStorageArchive(std::move(archive_storage_keys),
                                                      temporary_path, additional_entries);
  if (!result) {
    spdlog::error("Failed to create replay archive for epoch {}.", epoch_number);
    return false;
  }

  // Then move the file to the output path.
  CreateDirectoryIfNotExists(options.output_path);
  MoveFile(temporary_path, replay_archive_path);
  spdlog::info("Saved replay archive for epoch {} to {} with {} bytes.", epoch_number,
               replay_archive_path, FileSize(replay_archive_path));
  // Increment the number of archives created.
  archives_created++;
  return true;
}

}  // namespace commands
}  // namespace somnia
