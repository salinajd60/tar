#include "archive_gcp_command.h"

#include "somnia/storage/storage_archive_manager.h"

namespace somnia {
namespace commands {

CLI::App* ArchiveGcpCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("archive-gcp", "Manage a GCP archive for the storage database.");

  cmd->add_option("action", options.action, "Action to perform on the archive")
      ->required()
      ->check(CLI::IsMember({"backup", "restore"}));

  cmd->add_option("--storage-database-path", options.storage_database_path,
                  "Path to the storage database")
      ->required();
  cmd->add_option("--archive-path", options.archive_path, "Path to store the archive at GCP")
      ->required();
  cmd->add_flag("--force", options.force,
                "Force the action even if it may overwrite existing files");

  cmd->footer(
      "USAGE EXAMPLES:\n"
      "\tsomnia archive-gcp backup --storage-database-path storage/ --archive-path "
      "gs://somnia-storage/archive\n"
      "\tsomnia archive-gcp restore --storage-database-path storage/ --archive-path "
      "gs://somnia-storage/archive\n\n"
      "The gcp archive method requires the gcloud CLI to be installed and configured.\n"
      "Use `gcloud auth login` to authenticate with your Google Cloud account.");

  return cmd;
}

int ArchiveGcpCommand::Execute(const CLI::App* app) {
  if (options.action == "backup") {
    StorageArchiveManager::BackupToGcp(options.storage_database_path, options.archive_path);
  } else {
    StorageArchiveManager::RestoreFromGcp(options.storage_database_path, options.archive_path,
                                          options.force);
  }
  return 0;
}

}  // namespace commands
}  // namespace somnia
