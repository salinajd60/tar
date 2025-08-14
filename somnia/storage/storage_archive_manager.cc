#include "storage_archive_manager.h"

#include "somnia/storage/storage_database.h"
#include "somnia/storage/storage_key.h"

#include <rocksdb/env.h>

namespace somnia {

namespace {
void EnsureDatabaseDirectoryForBackup(const std::string& database_path) {
  if (!PathExists(database_path)) {
    spdlog::fatal("Database path does not exist: {}", database_path);
    return;
  }
  if (!PathExists(fmt::format("{}/db", database_path))) {
    spdlog::fatal("Database subdirectory does not exist: {}/db", database_path);
    return;
  }
}

void EnsureDatabaseDirectoryForRestore(const std::string& database_path, bool force) {
  if (PathExists(database_path)) {
    if (force) {
      spdlog::warn("Database already exists in directory {}, overwriting.", database_path);
      DeleteFileOrDirectory(database_path);
    } else {
      spdlog::fatal("Database already exists in directory {}.", database_path);
      return;
    }
  } else {
    CreateDirectoryIfNotExists(database_path);
  }
}

bool CanSkip(StorageKeyType storage_key_type, const std::string& database_path) {
  // We don't include the PBFT persistent state when migrating a storage database, as that is
  // local data to the node's identity.
  if (storage_key_type == StorageKeyType::PBFT_PERSISTENT_STATE) {
    return true;
  }

  // Skip if the database for this storage key type does not exist.
  if (!PathExists(fmt::format("{}/db/{}", database_path, storage_key_type))) {
    return true;
  }

  return false;
}

// RAII wrapper for RocksDB file locks to ensure automatic unlocking
class FileLockGuard {
public:
  FileLockGuard() : env(rocksdb::Env::Default()) {}

  void AddLock(std::string file_path) {
    rocksdb::FileLock* file_lock = nullptr;
    rocksdb::Status status = env->LockFile(file_path, &file_lock);
    if (status.ok()) {
      locks_.emplace_back(file_lock);
    } else {
      spdlog::fatal("Failed to lock file: {}", status.ToString());
    }
  }

  // Add a file lock to be managed
  void AddLock(rocksdb::FileLock* lock) {
    if (lock != nullptr) {
      locks_.emplace_back(lock);
    }
  }

  // Destructor automatically unlocks all files
  ~FileLockGuard() {
    for (auto* lock : locks_) {
      rocksdb::Status status = env->UnlockFile(lock);
      if (!status.ok()) {
        spdlog::error("Failed to unlock file: {}", status.ToString());
      }
    }
  }

  NON_COPYABLE_OR_MOVABLE(FileLockGuard);

private:
  rocksdb::Env* env;
  std::vector<rocksdb::FileLock*> locks_;
};
}  // namespace

// The gcp archive method uses `gcloud storage cp` which is semantically equivalent to `gsutil cp`.
// These are two different implementations, with `gcloud storage cp` being preferable for its
// better performance.
void StorageArchiveManager::BackupToGcp(const std::string& database_path,
                                        const std::string& gcp_destination) {
  EnsureDatabaseDirectoryForBackup(database_path);

  // Lock database files to prevent modification during archival.
  FileLockGuard lock_guard;
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    if (CanSkip(storage_key_type, database_path)) {
      return;
    }

    lock_guard.AddLock(fmt::format("{}/db/{}/LOCK", database_path, storage_key_type));

    std::string command =
        fmt::format("gcloud storage cp --recursive --quiet {}/db/{} {}/{}", database_path,
                    storage_key_type, gcp_destination, storage_key_type);
    spdlog::info("Executing: {}", command.c_str());
    auto result = system(command.c_str());
    if (result != 0) {
      spdlog::fatal("Failed to backup {} to GCP: {}. Error code: {}", storage_key_type,
                    gcp_destination, result);
      return;
    }
  });

  // File locks will be automatically unlocked when lock_guard goes out of scope.
}

void StorageArchiveManager::RestoreFromGcp(const std::string& database_path,
                                           const std::string& gcp_source, bool force) {
  // Ensure that no db directory exists inside the target directory and then create it.
  std::string in_database_directory = fmt::format("{}/db/", database_path);
  EnsureDatabaseDirectoryForRestore(in_database_directory, force);

  // Extract the tarball into the created db directory.
  std::string command =
      fmt::format("gcloud storage cp --recursive --quiet {} {}", gcp_source, in_database_directory);

  spdlog::info("Executing: {}", command.c_str());
  auto result = system(command.c_str());
  if (result != 0) {
    spdlog::fatal("Failed to restore from GCP: {}. Error code: {}", gcp_source, result);
  }
}

void StorageArchiveManager::BackupToTar(const std::string& database_path,
                                        const std::string& tar_file) {
  EnsureDatabaseDirectoryForBackup(database_path);

  // Lock database files to prevent modification during archival.
  FileLockGuard lock_guard;
  std::string command = fmt::format("tar cf {} -I \"gzip -1\" -C {}/db/", tar_file, database_path);
  ForEachStorageKeyType([&](StorageKeyType storage_key_type) {
    if (CanSkip(storage_key_type, database_path)) {
      return;
    }

    lock_guard.AddLock(fmt::format("{}/db/{}/LOCK", database_path, storage_key_type));

    command += fmt::format(" {}", storage_key_type);
  });

  spdlog::info("Executing: {}", command.c_str());

  auto result = system(command.c_str());
  if (result != 0) {
    spdlog::fatal("Failed to backup storage databaseto tar: {}. Error code: {}", tar_file, result);
  }

  // File locks will be automatically unlocked when lock_guard goes out of scope.
}

void StorageArchiveManager::RestoreFromTar(const std::string& database_path,
                                           const std::string& tar_file, bool force) {
  // Ensure that no db directory exists inside the target directory and then create it.
  std::string in_database_directory = fmt::format("{}/db/", database_path);
  EnsureDatabaseDirectoryForRestore(in_database_directory, force);

  // Extract the tarball into the created db directory.
  std::string command = fmt::format("tar xf {} -C {}", tar_file, in_database_directory);
  spdlog::info("Executing: {}", command.c_str());
  auto result = system(command.c_str());
  if (result != 0) {
    spdlog::fatal("Failed to restore from tar: {}. Error code: {}", tar_file, result);
  }
}

}  // namespace somnia