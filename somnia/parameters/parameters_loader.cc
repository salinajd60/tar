#include "somnia/parameters/parameters_loader.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"
#include "somnia/parameters/parameters.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/parameters/transaction_injection/transaction_injection_parameters.h"
#include <CLI/CLI.hpp>
#include <glaze/glaze.hpp>
#include <algorithm>
#include <limits>
#include <sstream>
#include <type_traits>

namespace somnia {

// We use glaze reflection to get the nested ChainParameter values, and convert them to CLI11 types.
struct ChainParametersFlagsRegistryHelper {
  struct FlagTypeNotSupported {};

  // This will return the flag value given a parameter of type T. The returned type must be a valid
  // CLI11 flag type. If the type is not supported in flags, FlagTypeNotSupported{} is returned.
  template <typename T>
  static auto ConvertParameterValueToFlagValue(const T& value) {
    if constexpr (std::is_same_v<T, std::string>) {
      // Strings are natively supported.
      return value;
    } else if constexpr (std::is_same_v<T, bool>) {
      // Booleans are natively supported.
      return value;
    } else if constexpr (traits::IsFloatingPoint<T>) {
      // Use doubles for float or double.
      return static_cast<double>(value);
    } else if constexpr (std::is_same_v<T, uint256>) {
      // Uint256s are passed as hex strings.
      return value.ToHexString();
    } else if constexpr (traits::IsIntegral<T>) {
      // Otherwise use integers.
      if constexpr (std::is_signed_v<T>) {
        return static_cast<std::int64_t>(value);
      } else {
        return static_cast<std::uint64_t>(value);
      }
    } else if constexpr (traits::IsArray<T>::value) {
      if constexpr (std::is_same_v<std::decay_t<typename T::value_type>, std::uint8_t>) {
        // This is a byte array (Address, Hash, etc). Interpret it as a hex string.
        return BytesToHex(value);
      } else {
        // This is a different type of array. This is not currently supported.
        return FlagTypeNotSupported{};
      }
    } else if constexpr (std::is_same_v<T, RealClock::duration> ||
                         std::is_same_v<T, MonotonicClock::duration>) {
      // Pass durations in milliseconds.
      return static_cast<std::int64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(value).count());
    } else if constexpr (traits::IsOptional<T>::value) {
      // This is an Optional. CLI11 natively supports 'container' types, so we only need to convert
      // the contained type.
      using InnerParameterType = T::value_type;
      using InnerFlagType =
          std::invoke_result_t<decltype(ConvertParameterValueToFlagValue<InnerParameterType>),
                               InnerParameterType>;
      if constexpr (std::is_same_v<InnerFlagType, FlagTypeNotSupported>) {
        return FlagTypeNotSupported{};
      } else {
        Optional<InnerFlagType> flag_value = std::nullopt;
        if (value.has_value()) {
          flag_value.emplace(ConvertParameterValueToFlagValue(*value));
        }
        return flag_value;
      }
    } else if constexpr (std::is_same_v<T, std::vector<Address>>) {
      std::vector<std::string> addresses;
      std::transform(value.begin(), value.end(), std::back_inserter(addresses),
                     [](const Address& address) { return AddressToHexString(address); });
      return addresses;
    } else {
      return FlagTypeNotSupported{};
    }
  }

  // This reverses the above mapping, and goes from a flag value to the actual parameter value.
  template <typename T, typename FlagType>
  static T ConvertFlagValueToParameterValue(const FlagType& value) {
    static_assert(kParameterTypeIsValidFlag<T>);

    if constexpr (std::is_same_v<T, std::string>) {
      // Strings are natively supported.
      return value;
    } else if constexpr (std::is_same_v<T, bool>) {
      // Booleans are natively supported.
      return value;
    } else if constexpr (traits::IsFloatingPoint<T>) {
      // We use doubles for floating points.
      return static_cast<T>(value);
    } else if constexpr (std::is_same_v<T, uint256>) {
      // Uint256s are passed as hex strings, so we need to parse the hex string.
      return uint256::FromHexString(value);
    } else if constexpr (traits::IsIntegral<T>) {
      // Otherwise use integers.
      return static_cast<T>(value);
    } else if constexpr (traits::IsArray<T>::value) {
      if constexpr (std::is_same_v<std::decay_t<typename T::value_type>, std::uint8_t>) {
        // This is a byte array (Address, Hash, etc). It was passed as a hex string.
        return HexToArray<T>(value);
      } else {
        // This is a different type of array. This is not currently supported.
        return FlagTypeNotSupported{};
      }
    } else if constexpr (std::is_same_v<T, RealClock::duration> ||
                         std::is_same_v<T, MonotonicClock::duration>) {
      // Durations are passed in milliseconds.
      return static_cast<T>(std::chrono::milliseconds(value));
    } else if constexpr (traits::IsOptional<T>::value) {
      // This is an Optional. We simply convert the inner type.
      using InnerParameterType = typename T::value_type;
      if constexpr (traits::IsOptional<FlagType>::value) {
        using InnerFlagType = typename FlagType::value_type;
        Optional<InnerParameterType> flag_type = std::nullopt;
        if (value.has_value()) {
          flag_type.emplace(
              ConvertFlagValueToParameterValue<InnerParameterType, InnerFlagType>(*value));
        }
        return flag_type;
      } else {
        return FlagTypeNotSupported{};
      }
    } else if constexpr (std::is_same_v<T, std::vector<Address>>) {
      std::vector<Address> addresses;
      std::transform(value.begin(), value.end(), std::back_inserter(addresses),
                     [](const std::string& address) { return HexStringToAddress(address); });
      return addresses;
    } else {
      return FlagTypeNotSupported{};
    }
  }

  // This gives the chance to transform the help message based on the parameter type.
  template <typename T>
  static std::string TransformHelpMessage(const std::string& help_message) {
    if constexpr (std::is_same_v<T, RealClock::duration> ||
                  std::is_same_v<T, MonotonicClock::duration>) {
      // Durations are passed in milliseconds.
      return fmt::format("{} (in milliseconds)", help_message);
    } else {
      return help_message;
    }
  }

  // This is the type of the CLI11 option, given an actual parameter type.
  template <typename T>
  using FlagTypeForParameterType =
      std::invoke_result_t<decltype(ConvertParameterValueToFlagValue<std::decay_t<T>>), T>;

  // The parameter type T is a valid flag if ConvertParameterValueToFlagValue does not return
  // FlagTypeNotSupported.
  template <typename T>
  static constexpr bool kParameterTypeIsValidFlag =
      !std::is_same_v<FlagTypeForParameterType<T>, FlagTypeNotSupported>;

  // This will call the given lambda for each nested key in an object.
  template <typename T, typename Func>
  static void ForEachNestedKey(T& object, std::vector<std::string>& object_stack, Func&& func) {
    // Get all the reflected keys and values of the object.
    constexpr std::size_t kNumKeys = glz::reflect<T>::size;
    auto keys = glz::reflect<T>::keys;
    auto values = glz::to_tie(object);

    // And iterate through the keys.
    auto iterate_key = [&]<std::size_t kKeyIndex>() {
      const auto& key_name = glz::get<kKeyIndex>(keys);
      auto& value = glz::get<kKeyIndex>(values);

      object_stack.emplace_back(key_name);
      if constexpr (glz::detail::reflectable<decltype(value)>) {
        // This value is itself an object. Recursively call with this key.
        ForEachNestedKey(value, object_stack, func);
      } else {
        // This value is not an object. Call the callback.
        func(JoinString(object_stack, "."), value);
      }
      object_stack.pop_back();
    };

    // Compile time loop to call `iterate_key` for each key index.
    auto compile_time_loop = [&]<size_t... kKeyIndices>(std::index_sequence<kKeyIndices...>) {
      (iterate_key.template operator()<kKeyIndices>(), ...);
    };
    compile_time_loop(std::make_index_sequence<kNumKeys>{});
  }
};

void ChainParametersFlagsRegistry::RegisterAllFlags(CLI::App& app,
                                                    const std::string& default_preset) {
  // Register a flag to set the preset before loading any overrides.
  app.add_option("--parameters-preset", presets,
                 "The parameters preset to load (can repeat flag to apply multiple).")
      ->default_val(default_preset);

  // Iterate through the keys of a default ChainParameters and VersionedProtocolParameters to add
  // the list of options.
  auto register_flags_from_struct = [&](CLI::Option_group& params_group,
                                        Optional<std::string> initial_object,
                                        const auto& default_struct_value) {
    std::vector<std::string> object_stack;
    if (initial_object) {
      object_stack.emplace_back(*initial_object);
    }
    Optional<const char*> help_message_for_next_key;
    ChainParametersFlagsRegistryHelper::ForEachNestedKey(
        default_struct_value, object_stack, [&](std::string_view key, const auto& default_value) {
          using ParameterType = std::decay_t<decltype(default_value)>;

          if constexpr (std::is_same_v<ParameterType, detail::ParametersHelpMessage>) {
            // This is a help message. Make sure this is not a duplicate help message.
            if (help_message_for_next_key) {
              spdlog::critical(
                  "ChainParameters contains multiple HELP messages between two "
                  "properties. This is invalid. The second HELP is on file {} line {}",
                  default_value.file, default_value.line);
              RELEASE_ASSERT(false);
            }

            // Then set the help message for the next key.
            help_message_for_next_key = default_value.message;
            return;
          }

          if constexpr (ChainParametersFlagsRegistryHelper::kParameterTypeIsValidFlag<
                            ParameterType>) {
            // Get the default flag value for this parameter.
            auto default_flag_value =
                ChainParametersFlagsRegistryHelper::ConvertParameterValueToFlagValue(default_value);

            // Register the flag with dereferenced params_group
            RegisterFlag<ParameterType, decltype(default_flag_value)>(
                params_group, key, default_flag_value, help_message_for_next_key);
          }

          // And reset the help message whether it is a supported parameter or not.
          help_message_for_next_key.reset();
        });
  };

  // Register the flags for the ChainParameters.
  {
    auto* params_group = app.add_option_group("Chain Parameters", "Chain configuration parameters");
    ChainParameters chain_parameters;
    register_flags_from_struct(*params_group, std::nullopt, chain_parameters);
  }

  // Register the flags for the VersionedProtocolParameters. Setting these flags will change the
  // value for all hard forks.
  {
    auto* params_group =
        app.add_option_group("Versioned Protocol Parameters", "Parameters for all hard forks");
    VersionedProtocolParameters versioned_parameters;
    register_flags_from_struct(*params_group, "versioned_protocol_parameters",
                               versioned_parameters);
  }
}

template <typename T, typename FlagType>
void ChainParametersFlagsRegistry::RegisterFlag(CLI::Option_group& app, std::string_view key,
                                                const FlagType& default_value,
                                                Optional<const char*> help_message) {
  std::string option_name = "--" + std::string(key);
  // Create the option name by replacing underscores with dashes to keep it kebab case consistent
  std::ranges::replace(option_name, '_', '-');

  // Prepare the help message
  std::string help_msg = help_message ? *help_message : "Auto-generated ChainParameters parameter";

  // Transform it based on the parameter type.
  help_msg = ChainParametersFlagsRegistryHelper::TransformHelpMessage<T>(help_msg);

  // Create a RegisteredFlag<T> to hold the storage
  auto flag = std::make_unique<RegisteredFlag<FlagType>>();
  flag->flag_name = option_name;
  flag->help_message = help_msg;
  flag->storage = default_value;
  flag->default_value_storage = default_value;

  // Add the option to the app, binding it to flag->storage
  flag->option = app.add_option(option_name, flag->storage, help_msg)->default_val(default_value);

  // Store the flag in the registered_flags map
  RELEASE_ASSERT(!registered_flags.count(std::string(key)));
  registered_flags.emplace(std::string(key), std::move(flag));
}

ChainParameters ChainParametersFlagsRegistry::LoadParametersFromFlags(const CLI::App& app) {
  // Load the chain parameters from the presets.
  ChainParameters chain_parameters;
  for (const std::string& preset : presets) {
    ChainParametersLoader::ApplyNamedPreset(chain_parameters, preset);
  }

  // And apply the overrides to the ChainParameters.
  auto apply_flags_to_struct = [this](auto& struct_value,
                                      const Optional<std::string>& initial_object) {
    std::vector<std::string> object_stack;
    if (initial_object) {
      object_stack.emplace_back(*initial_object);
    }
    ChainParametersFlagsRegistryHelper::ForEachNestedKey(
        struct_value, object_stack, [&](std::string_view key, auto& value) {
          if constexpr (ChainParametersFlagsRegistryHelper::kParameterTypeIsValidFlag<
                            decltype(value)>) {
            if (!registered_flags.count(key)) {
              // This was not a valid flag. Skip.
              return;
            }

            // Lookup the flag for this key, casting it to it's flag type.
            using FlagType =
                ChainParametersFlagsRegistryHelper::FlagTypeForParameterType<decltype(value)>;
            const RegisteredFlag<FlagType>& flag =
                static_cast<const RegisteredFlag<FlagType>&>(*registered_flags.at(key));
            if (flag.option->count() == 0) {
              // This flag was not overridden. Don't apply the parameter.
              return;
            }

            // Then convert the flag value to the parameter value.
            value = ChainParametersFlagsRegistryHelper::ConvertFlagValueToParameterValue<
                std::decay_t<decltype(value)>, FlagType>(flag.storage);
            spdlog::info("Set ChainParameters key {} to value {}", key, value);
          }
        });
  };
  apply_flags_to_struct(chain_parameters, std::nullopt);

  // And also support overriding a VersionedProtocolParameter for all hard forks.
  chain_parameters.protocol_parameters.ForEachVersionedParameters(
      [&](VersionedProtocolParameters& versioned_parameters) {
        apply_flags_to_struct(versioned_parameters, "versioned_protocol_parameters");
      });

  // Load committee overrides (if a file was specified).
  chain_parameters.protocol_parameters.epoch_committee_override_parameters
      .LoadOverridesFromFileIfPresent();

  // And load additional transaction injections (if a file was specified).
  chain_parameters.protocol_parameters.injected_transaction_parameters
      .LoadAdditionalInjectionsFromFileIfPresent();

  return chain_parameters;
}

void ChainParametersLoader::ApplyLocalChainParameters(ChainParameters& chain_parameters) {
  chain_parameters.local_parameters.pbft_local_parameters =
      pbft::PbftLocalParameters::LowTimeoutPbftLocalParameters();
  chain_parameters.local_parameters.bootstrap_parameters.time_to_wait_for_bootstrap =
      std::chrono::seconds(1);
  chain_parameters.local_parameters.consensus_manager_heartbeat_interval =
      std::chrono::milliseconds(100);
  chain_parameters.local_parameters.bootstrap_parameters.tick_interval =
      std::chrono::milliseconds(50);
  chain_parameters.local_parameters.storage_database_local_parameters.num_bulk_read_workers = 2;
  chain_parameters.local_parameters.num_transaction_batcher_finalisation_workers = 2;
  chain_parameters.local_parameters.api_parameters.num_fast_api_shards = 2;
  chain_parameters.local_parameters.api_parameters.num_slow_api_shards = 2;
  chain_parameters.local_parameters.num_consensus_validation_workers = 2;
  chain_parameters.local_parameters.num_validation_workers = 2;
  // We don't setup the hard forks in the local chain parameters, so that the latest versioned
  // parameters are always used.
}

void ChainParametersLoader::ApplyBaseProductionChainParameters(ChainParameters& chain_parameters) {
  // Default the storage directory path to a fixed local directory.
  chain_parameters.local_parameters.storage_database_directory = "/tmp/somnia";

  // Set the epoch length to 5 minutes.
  chain_parameters.protocol_parameters.ledger_blocks_per_epoch = 3000;

  // Set the ice database sizes.
  chain_parameters.protocol_parameters.world_state_protocol_parameters.bls_link_state_parameters
      .initial_in_memory_cache_size_elements = 8ull * 1024 * 1024;
  chain_parameters.protocol_parameters.world_state_protocol_parameters.account_state_parameters
      .initial_in_memory_cache_size_elements =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(0)
          .account_state_cache_size;
  chain_parameters.protocol_parameters.world_state_protocol_parameters.contract_storage_parameters
      .initial_in_memory_cache_size_elements =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(0)
          .contract_storage_cache_size;

  // Set the ice local block cache sizes.
  chain_parameters.local_parameters.world_state_local_parameters.bls_link_state_parameters
      .local_immutable_block_cache_size_elements = 8ull * 1024 * 1024;
  chain_parameters.local_parameters.world_state_local_parameters.account_state_parameters
      .local_immutable_block_cache_size_elements = 8ull * 1024 * 1024;
  chain_parameters.local_parameters.world_state_local_parameters.contract_storage_parameters
      .local_immutable_block_cache_size_elements = 8ull * 1024 * 1024;

  // Set a slower peer discovery.
  chain_parameters.local_parameters.peer_discovery_min_interval_seconds = 5;
  chain_parameters.local_parameters.peer_discovery_max_interval_seconds = 15;

  // Set the ring buffer size.
  chain_parameters.local_parameters.backend_ring_buffer_size = 64ull * 1024 * 1024;

  // For now we just use the interpreter.
  chain_parameters.local_parameters.prism_parameters.enable_compiler = false;

  // We don't currently allow transaction batches on our testnet.
  chain_parameters.protocol_parameters.allow_transaction_batches = false;

  // By default we use the somnia-archive bucket for the storage archives. This does not need
  // to be a trusted source for safety or liveness, as all nodes will request from the network
  // as a backup, and the data is fully verifiable, so there is no decentralisation sacrifice
  // by defaulting this.
  chain_parameters.local_parameters.storage_database_local_parameters.archive_url =
      "https://storage.googleapis.com/somnia-epoch-archives/{archive_name}.bin";
}

void ChainParametersLoader::ApplyMainnetChainParameters(ChainParameters& chain_parameters) {
  ApplyBaseProductionChainParameters(chain_parameters);

  // Set current (static) seed peer address & hostname for mainnet.
  chain_parameters.local_parameters.seed_peer.peer_address =
      HexStringToAddress("0x48d3731aee37b8ca88d2165aa9593f3d030b7ed8");
  chain_parameters.local_parameters.seed_peer.hostname = "peer-0.infra.mainnet.somnia.network";

  // Set current metrics proxy endpoint for mainnet.
  chain_parameters.local_parameters.metrics_proxy_hostname = "metrics.infra.mainnet.somnia.network";

  // The Mainnet created its genesis block at 11:35am UTC 22nd May 2025.
  HardForkBlockParameters& mainnet_hard_fork_parameters =
      chain_parameters.protocol_parameters.hard_fork_block_parameters;

  // The mainnet was launched after these hard forks.
  mainnet_hard_fork_parameters.table_hard_fork_block_number = 0;
  mainnet_hard_fork_parameters.napkin_hard_fork_block_number = 0;
  mainnet_hard_fork_parameters.sink_hard_fork_block_number = 0;
  mainnet_hard_fork_parameters.mop_hard_fork_block_number = 0;
  mainnet_hard_fork_parameters.lid_hard_fork_block_number = 0;

  // These are all scheduled for ~12PM UTC 25th July 2025.
  mainnet_hard_fork_parameters.poke_hard_fork_block_number = 55'034'000;
  mainnet_hard_fork_parameters.dam_hard_fork_block_number = 55'034'000;
  mainnet_hard_fork_parameters.box_hard_fork_block_number = 55'034'000;
  mainnet_hard_fork_parameters.mug_hard_fork_block_number = 55'034'000;

  // This has not been scheduled yet.
  mainnet_hard_fork_parameters.beige_hard_fork_block_number =
      std::numeric_limits<LedgerBlockNumber>::max();

  // Setup the versioned parameters for each hard fork.
  chain_parameters.protocol_parameters.SetupHardForks();

  chain_parameters.protocol_parameters.chain_id = 5031;
  chain_parameters.protocol_parameters.network_id = 5031;
}

void ChainParametersLoader::ApplyTestnetChainParameters(ChainParameters& chain_parameters) {
  ApplyBaseProductionChainParameters(chain_parameters);

  // Set current (static) seed peer address & hostname for testnet.
  chain_parameters.local_parameters.seed_peer.peer_address =
      HexStringToAddress("0xdacb89974980ae907e5fd39d78f3376178ee811a");
  chain_parameters.local_parameters.seed_peer.hostname = "peer-0.infra.testnet.somnia.network";

  // Set current metrics proxy endpoint for testnet.
  chain_parameters.local_parameters.metrics_proxy_hostname = "metrics.infra.testnet.somnia.network";

  // The Testnet created its genesis block ~12am UTC 20th February 2025.
  HardForkBlockParameters& testnet_hard_fork_parameters =
      chain_parameters.protocol_parameters.hard_fork_block_parameters;

  // This is set to ~1pm UTC 6th March 2025.
  testnet_hard_fork_parameters.table_hard_fork_block_number = 12'364'000;

  // This is set to ~12pm UTC 7th April 2025.
  testnet_hard_fork_parameters.napkin_hard_fork_block_number = 39'787'000;

  // This is set to ~1PM UTC 22nd of April 2025.
  testnet_hard_fork_parameters.sink_hard_fork_block_number = 52'687'885;

  // This is set to ~2PM UTC 8th May 2025.
  testnet_hard_fork_parameters.mop_hard_fork_block_number = 66'279'555;

  // This is set to ~4PM UTC 19th May 2025.
  testnet_hard_fork_parameters.lid_hard_fork_block_number = 75'783'250;

  // This is set to ~12PM UTC 19th June 2025.
  testnet_hard_fork_parameters.poke_hard_fork_block_number = 102'113'170;

  // This is set to ~1PM UTC 2nd July 2025.
  testnet_hard_fork_parameters.dam_hard_fork_block_number = 112'772'000;

  // This is set to ~5PM UTC 3rd July 2025.
  testnet_hard_fork_parameters.box_hard_fork_block_number = 113'763'638;

  // This is set to ~11AM UTC 21st July 2025.
  testnet_hard_fork_parameters.mug_hard_fork_block_number = 129'024'868;

  // This has not been scheduled yet.
  testnet_hard_fork_parameters.beige_hard_fork_block_number =
      std::numeric_limits<LedgerBlockNumber>::max();

  // Setup the versioned parameters for each hard fork.
  chain_parameters.protocol_parameters.SetupHardForks();

  // Testnet schedules the Bottle transaction injection.
  chain_parameters.protocol_parameters.injected_transaction_parameters.scheduled_injections = {
      kTestnetBottleTransactionInjection};
}

void ChainParametersLoader::ApplyDevnetChainParameters(ChainParameters& chain_parameters) {
  ApplyBaseProductionChainParameters(chain_parameters);

  // Set current (static) seed peer address & hostname for devnet.
  chain_parameters.local_parameters.seed_peer.peer_address =
      HexStringToAddress("0x12a76e09bae1934265a1aea2812e0c772f372f8d");
  chain_parameters.local_parameters.seed_peer.hostname = "peer-0.infra.devnet.somnia.network";

  // Set current metrics proxy endpoint for devnet.
  chain_parameters.local_parameters.metrics_proxy_hostname = "metrics.infra.devnet.somnia.network";

  // The Devnet created its genesis block ~2pm UTC 27th March 2025.
  HardForkBlockParameters& devnet_hard_fork_parameters =
      chain_parameters.protocol_parameters.hard_fork_block_parameters;

  // This is set to ~1pm UTC 31st March 2025.
  devnet_hard_fork_parameters.table_hard_fork_block_number = 3'374'000;

  // This is set to ~1pm UTC 1st April 2025.
  devnet_hard_fork_parameters.napkin_hard_fork_block_number = 4'238'000;

  // This is set to ~5PM UTC 17th of April 2025.
  devnet_hard_fork_parameters.sink_hard_fork_block_number = 18'161'906;

  // This is set to ~5PM UTC 2nd May 2025.
  devnet_hard_fork_parameters.mop_hard_fork_block_number = 30'391'961;

  // This is set to ~11am UTC 19th May 2025.
  devnet_hard_fork_parameters.lid_hard_fork_block_number = 44'792'250;

  // This is set to ~11PM UTC 17th June 2025.
  devnet_hard_fork_parameters.poke_hard_fork_block_number = 69'968'998;

  // This is set to ~1PM UTC 24th June 2025.
  devnet_hard_fork_parameters.dam_hard_fork_block_number = 75'614'000;

  // This is set to ~1PM UTC 3rd July 2025.
  devnet_hard_fork_parameters.box_hard_fork_block_number = 83'236'000;

  // This is set to ~2:30PM UTC 17th July 2025.
  devnet_hard_fork_parameters.mug_hard_fork_block_number = 94'237'411;

  // This has not been scheduled yet.
  devnet_hard_fork_parameters.beige_hard_fork_block_number =
      std::numeric_limits<LedgerBlockNumber>::max();

  // Setup the versioned parameters for each hard fork.
  chain_parameters.protocol_parameters.SetupHardForks();
}

void ChainParametersLoader::ApplyArchiveNodeChainParameters(ChainParameters& chain_parameters) {
  // Disable storage database pruning.
  chain_parameters.local_parameters.storage_database_local_parameters.target_database_size_bytes =
      0;

  // Force the node to leave no gaps in the history when restarting.
  chain_parameters.local_parameters.bootstrap_parameters.no_history_gaps = true;
}

void ChainParametersLoader::ApplyRpcNodeChainParameters(ChainParameters& chain_parameters) {
  // Allow the node to serve historical RPCs.
  chain_parameters.local_parameters.enable_historical_state_indices = true;

  // And allow the node to trace committed transactions.
  chain_parameters.local_parameters.enable_tracing_support = true;
}

void ChainParametersLoader::ApplyMainnetSmallChainParameters(ChainParameters& chain_parameters) {
  // Apply the mainnet parameters.
  ApplyMainnetChainParameters(chain_parameters);

  // But reduce the cache size so that this can be ran locally. This makes this preset not
  // compatible with the actual mainnet.
  chain_parameters.protocol_parameters.world_state_protocol_parameters.bls_link_state_parameters
      .initial_in_memory_cache_size_elements = 8192;
  chain_parameters.protocol_parameters.world_state_protocol_parameters.account_state_parameters
      .initial_in_memory_cache_size_elements = 8192;
  chain_parameters.protocol_parameters.world_state_protocol_parameters.contract_storage_parameters
      .initial_in_memory_cache_size_elements = 8192;
  chain_parameters.local_parameters.world_state_local_parameters.bls_link_state_parameters
      .local_immutable_block_cache_size_elements = 8192;
  chain_parameters.local_parameters.world_state_local_parameters.account_state_parameters
      .local_immutable_block_cache_size_elements = 8192;
  chain_parameters.local_parameters.world_state_local_parameters.contract_storage_parameters
      .local_immutable_block_cache_size_elements = 8192;
  chain_parameters.protocol_parameters.ForEachVersionedParameters(
      [&](VersionedProtocolParameters& versioned_parameters) {
        versioned_parameters.account_state_cache_size = 8192;
        versioned_parameters.contract_storage_cache_size = 8192;
      });
}

void ChainParametersLoader::ApplyNamedPreset(ChainParameters& chain_parameters,
                                             const std::string& preset_name) {
  spdlog::info("Applying ChainParameters preset {}", preset_name);
  if (preset_name == "mainnet") {
    ApplyMainnetChainParameters(chain_parameters);
  } else if (preset_name == "testnet") {
    ApplyTestnetChainParameters(chain_parameters);
  } else if (preset_name == "devnet") {
    ApplyDevnetChainParameters(chain_parameters);
  } else if (preset_name == "production") {
    ApplyBaseProductionChainParameters(chain_parameters);
  } else if (preset_name == "archive") {
    ApplyArchiveNodeChainParameters(chain_parameters);
  } else if (preset_name == "rpc") {
    ApplyRpcNodeChainParameters(chain_parameters);
  } else if (preset_name == "local") {
    ApplyLocalChainParameters(chain_parameters);
  } else if (preset_name == "mainnet-small") {
    ApplyMainnetSmallChainParameters(chain_parameters);
  } else if (preset_name == "default") {
    // Nothing to apply.
  } else {
    spdlog::fatal("Unknown chain parameters preset {}", preset_name);
  }
}

}  // namespace somnia