#pragma once

#include "somnia/commands/command.h"
#include "somnia/contracts/node_committee.h"
#include "somnia/lib/json.h"
#include <CLI/CLI.hpp>

namespace somnia {
namespace commands {

class GetEpochCommitteeCommand : public Command {
public:
  CLI::App* Configure(CLI::App& app) override;
  int Execute(const CLI::App* app) override;

private:
  // Same as NodeCommitteeContract::Node, but with staked_amount replaced with json::Quantity. Used
  // for JSON serialisation purposes.
  struct NodeInfo {
    Address node_address;
    json::Quantity<uint256> staked_amount;
    NodeCommitteeContract::PublicKeys public_keys;

    static NodeInfo FromNode(NodeCommitteeContract::Node node) {
      return {node.node_address, node.staked_amount, node.public_keys};
    }
  };

  struct Options {
    std::string rpc_url;
    std::string epoch_type;
  };
  Options options;
};

}  // namespace commands
}  // namespace somnia
