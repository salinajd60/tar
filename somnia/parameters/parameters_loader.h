#pragma once

#include "somnia/parameters/parameters.h"

namespace CLI {
class App;
class Option;
class Option_group;
}  // namespace CLI

namespace somnia {

struct ChainParametersLoader {
  // This can be used in tests for faster timeouts.
  static void ApplyLocalChainParameters(ChainParameters& chain_parameters);

  // These are our parameters for DevNet, TestNet, and Mainnet.
  static void ApplyBaseProductionChainParameters(ChainParameters& chain_parameters);
  static void ApplyMainnetChainParameters(ChainParameters& chain_parameters);
  static void ApplyTestnetChainParameters(ChainParameters& chain_parameters);
  static void ApplyDevnetChainParameters(ChainParameters& chain_parameters);

  // These are used on top of the above presets to control local behaviour.
  static void ApplyArchiveNodeChainParameters(ChainParameters& chain_parameters);
  static void ApplyRpcNodeChainParameters(ChainParameters& chain_parameters);

  // This is used for testing.
  static void ApplyMainnetSmallChainParameters(ChainParameters& chain_parameters);

  static void ApplyNamedPreset(ChainParameters& chain_parameters, const std::string& preset_name);
};

// This can be used to add all chain parameters as command line flags to a CLI11 app. The
// `ChainParametersFlagsRegistry` must outlive the CLI app. We use glaze reflection to get the
// nested ChainParameter values
struct ChainParametersFlagsRegistry {
  void RegisterAllFlags(CLI::App& app, const std::string& default_preset = "testnet");
  ChainParameters LoadParametersFromFlags(const CLI::App& app);

private:
  struct RegisteredValueBase {
    virtual ~RegisteredValueBase() = default;
  };

  template <typename T>
  struct RegisteredFlag : RegisteredValueBase {
    std::string flag_name;
    std::string help_message;
    T storage;
    T default_value_storage;
    CLI::Option* option;
  };

  std::vector<std::string> presets;
  UnorderedMap<std::string, std::unique_ptr<RegisteredValueBase>> registered_flags;

  template <typename T, typename FlagType>
  void RegisterFlag(CLI::Option_group& app, std::string_view key, const FlagType& default_value,
                    Optional<const char*> help_message);
};

// These are presets that can be loaded with a CLI flag.
struct ChainParameterPresets {};

}  // namespace somnia
