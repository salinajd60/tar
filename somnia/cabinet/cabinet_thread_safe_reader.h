#pragma once

#include "cabinet.h"
#include "somnia/cabinet/parameters.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/ops.h"
#include "somnia/lib/optional.h"
#include "somnia/lib/random_access_file_reader.h"
#include "somnia/storage/snapshottable_file.h"
#include "somnia/storage/storage_database.h"

namespace somnia::cabinet {

// A `CabinetThreadSafeReader` can be given the file path of the file that Cabinet uses to store
// contracts. It is then able to read directly from that file to load a contract, without any
// thread-safety concerns with the underlying Cabinet instance.
//
// This reader does not maintain its own application-space cache, instead relying on the linux file
// system cache. This makes it slower than Cabinet but appropriate for offline or API use cases.
struct CabinetThreadSafeReader {
  CabinetThreadSafeReader(const std::string& cabinet_file_path);

  Cabinet::ContractHandle GetContractHandle(const Cabinet::ContractKey& key);

private:
  RandomAccessFileReader cabinet_file_reader;
};
}  // namespace somnia::cabinet
