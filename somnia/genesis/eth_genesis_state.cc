#include "eth_genesis_state.h"
#include "somnia/lib/json_encoding.h"

namespace somnia {

ETHGenesisState ETHGenesisState::LoadETHGenesisState(const std::string& json_path) {
  spdlog::info("Loading ETH genesis state from {}", json_path);

  // Read the JSON path.
  std::string encoded_json = ReadStringFile(json_path);

  // And then deserialise the genesis state.
  ETHGenesisState genesis_state;
  if (!json::TryDeserialiseJSON(encoded_json, genesis_state)) {
    spdlog::fatal("Parsing ETH genesis state JSON from {} failed.", json_path);
  }
  return genesis_state;
}

}  // namespace somnia