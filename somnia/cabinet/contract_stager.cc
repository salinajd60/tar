#include "contract_stager.h"

namespace somnia::cabinet {

void ContractStager::Stage(const Address& account_address, ByteSpanConst contract_data) {
  ContractIndex contract_index = staged_contract_storage.size();
  staged_contract_storage.emplace_back(contract_data.begin(), contract_data.end());
  contract_map.Set(account_address, contract_index);
}

Optional<ByteSpanConst> ContractStager::GetStaged(const Address& account_address) const {
  auto contract_index = contract_map.Get(account_address);
  if (contract_index.has_value()) {
    DEBUG_ASSERT(*contract_index < staged_contract_storage.size());
    return staged_contract_storage[*contract_index];
  } else {
    return std::nullopt;
  }
}

void ContractStager::Unstage(const Address& account_address) {
  contract_map.Remove(account_address);
}

void ContractStager::Reset() {
  contract_map.Reset();
  staged_contract_storage.clear();
}

ContractStager::Checkpoint ContractStager::CreateCheckpoint() const {
  Checkpoint checkpoint;
  checkpoint.map_checkpoint = contract_map.CreateCheckpoint();
  checkpoint.num_staged_contracts = staged_contract_storage.size();
  return checkpoint;
}

void ContractStager::RevertToCheckpoint(const Checkpoint& checkpoint) {
  contract_map.RevertToCheckpoint(checkpoint.map_checkpoint);
  staged_contract_storage.resize(checkpoint.num_staged_contracts);
}

void ContractStager::ToVector(std::vector<std::pair<Address, ByteSpanConst>>& output) {
  // Collect all staged contracts.
  output.clear();
  for (const auto& [address, contract_index] : contract_map.GetValues()) {
    DEBUG_ASSERT(contract_index < staged_contract_storage.size());
    output.emplace_back(address, ByteSpanConst(staged_contract_storage[contract_index]));
  }

  // Then sort by address, to get a deterministic ordering.
  std::sort(output.begin(), output.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
}

}  // namespace somnia::cabinet