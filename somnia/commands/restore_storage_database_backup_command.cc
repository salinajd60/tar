#include "somnia/commands/restore_storage_database_backup_command.h"

#include "somnia/storage/storage_database.h"
#include <spdlog/spdlog.h>

namespace somnia {
namespace commands {

CLI::App* RestoreStorageDatabaseBackupCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("restore-storage-database-backup",
                                 "Restores a new storage database from a storage database backup.");

  cmd->add_option("--backup-path", options.backup_path,
                  "The path to the storage database backup directory. This must exist.")
      ->required();
  cmd->add_option(
         "--target-path", options.target_path,
         "The directory to the new storage database path to restore to. This must not yet exist.")
      ->required();
  return cmd;
}

int RestoreStorageDatabaseBackupCommand::Execute(const CLI::App* app) {
  StorageDatabase::RestoreStorageDatabaseFromBackup(options.backup_path, options.target_path);
  return 0;
}

}  // namespace commands
}  // namespace somnia
