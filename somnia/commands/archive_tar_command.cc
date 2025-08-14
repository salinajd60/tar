#include "archive_tar_command.h"

#include "somnia/storage/storage_archive_manager.h"

namespace somnia {
namespace commands {

CLI::App* ArchiveTarCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("archive-tar", "Manage a tar archive for the storage database.");

  cmd->add_option("action", options.action, "Action to perform on the archive")
      ->required()
      ->check(CLI::IsMember({"backup", "restore"}));

  cmd->add_option("--storage-database-path", options.storage_database_path,
                  "Path to the storage database")
      ->required();
  cmd->add_option("--tar-path", options.tar_path, "Path to store the tarball")->required();
  cmd->add_flag("--force", options.force,
                "Force the action even if it may overwrite existing files");

  cmd->footer(
      "USAGE EXAMPLES:\n"
      "\tsomnia archive-tar backup --storage-database-path storage/ --tar-path storage.tar\n"
      "\tsomnia archive-tar restore --storage-database-path storage/ --tar-path storage.tar\n");

  return cmd;
}

int ArchiveTarCommand::Execute(const CLI::App* app) {
  if (options.action == "backup") {
    StorageArchiveManager::BackupToTar(options.storage_database_path, options.tar_path);
  } else {
    StorageArchiveManager::RestoreFromTar(options.storage_database_path, options.tar_path,
                                          options.force);
  }
  return 0;
}

}  // namespace commands
}  // namespace somnia
