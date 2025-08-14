#pragma once

#include "somnia/lib/common.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/protocol/resource_system_parameters.h"
#include "storage_archive_source.h"
#include "storage_database_protocol_sharing.h"
#include "storage_key.h"
#include "storage_parameters.h"

namespace somnia {

struct StorageArchiveManager {
  static void BackupToGcp(const std::string& database_path, const std::string& gcp_destination);
  static void RestoreFromGcp(const std::string& database_directory, const std::string& target_file,
                             bool force);
  static void BackupToTar(const std::string& database_directory, const std::string& target_file);
  static void RestoreFromTar(const std::string& database_directory, const std::string& target_file,
                             bool force);
};

}  // namespace somnia