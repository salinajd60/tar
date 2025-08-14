#include "somnia/contracts/contract_loader.h"
#include <glaze/glaze.hpp>

namespace somnia {

// The built Solidity contract.json has been embedded in the `contracts_json_embedded` build target.
SOMNIA_DEFINE_EMBEDDED_BINARY_FILE(contracts_json_embedded, kEmbeddedContractJSONData)

std::string EncodeFunctionSignatureArguments(const glz::json_t::array_t& parameters) {
  std::string output = "(";
  for (std::size_t i = 0; i < parameters.size(); i++) {
    if (parameters[i].contains("components")) {
      // This is a nested struct.
      output += EncodeFunctionSignatureArguments(parameters[i]["components"].get_array());
    } else {
      // This is a type to add.
      output += parameters[i]["type"].get_string();
    }

    if (i + 1 < parameters.size()) {
      output += ",";
    }
  }
  output += ")";
  return output;
}

Contract ContractLoader::LoadContract(const std::string& contract_name) {
  // Load the embedded contract JSON data.
  glz::json_t contract_data;
  auto error = glz::read_json(contract_data, kEmbeddedContractJSONData);
  RELEASE_ASSERT(!error);
  glz::json_t contracts = contract_data["contracts"];
  Optional<glz::json_t> contract_object;
  for (const auto& [other_contract_name, other_contract_object] : contracts.get_object()) {
    if (StringEndsWith(other_contract_name, contract_name)) {
      contract_object = other_contract_object;
    }
  }

  if (!contract_object) {
    spdlog::error("Failed to find contract with name {}", contract_name);
    RELEASE_ASSERT(false);
  }

  // Load the function signatures.
  UnorderedMap<std::string, std::string> function_signatures;
  for (const auto& abi_item : (*contract_object)["abi"].get_array()) {
    if (abi_item["type"].get_string() != "function") {
      continue;
    }

    std::string encoded_parameters =
        EncodeFunctionSignatureArguments(abi_item["inputs"].get_array());
    std::string function_name = abi_item["name"].get_string();
    std::string signature = function_name + encoded_parameters;
    function_signatures.emplace(function_name, signature);
  }

  Contract contract(HexToBytes((*contract_object)["bin"].get_string()),
                    HexToBytes((*contract_object)["bin-runtime"].get_string()),
                    function_signatures);
  return contract;
}

}  // namespace somnia
