#include "somnia/cabinet/cabinet_thread_safe_reader.h"

namespace somnia::cabinet {

CabinetThreadSafeReader::CabinetThreadSafeReader(const std::string& cabinet_file_path)
: cabinet_file_reader{cabinet_file_path} {}

Cabinet::ContractHandle
CabinetThreadSafeReader::GetContractHandle(const Cabinet::ContractKey& key) {
  // Read from the file, expecting the contract key to be within the cabinet file bounds.
  std::vector<std::uint8_t> output;
  output.resize(key.size_in_db_file);
  EXPECT(cabinet_file_reader.Read(key.offset_in_db_file, output));

  // Then create a cabinet handle containing this code.
  return Cabinet::ContractHandle{key, std::move(output)};
}

}  // namespace somnia::cabinet
