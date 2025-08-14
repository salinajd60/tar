#include "somnia/commands/node_command.h"

#include "somnia/node/node.h"
#include "somnia/parameters/parameters_loader.h"
#include "somnia/transport/metrics_server.h"
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/spdlog.h>
#include <chrono>
#include <mutex>
#include <semaphore>

namespace somnia {
namespace commands {

CLI::App* NodeCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("node", "Run a Somnia node");

  cmd->add_option("--key-file", options.key_file, "The file to read the private keys from.");

  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd);

  return cmd;
}

int NodeCommand::Execute(const CLI::App* app) {
  SetProcessName("somnia_node");
  spdlog::info("Node starting with build version {}", kBuildVersion);

  // Load the chain parameters
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Load the node's private keys.
  crypto::PrivateKeys private_keys;
  if (options.key_file.empty()) {
    spdlog::info(
        "--key-file has not been set, so the node will generate random private keys, and not "
        "contribute to consensus.");
    private_keys = crypto::PrivateKeys::GenerateRandomKeys();
  } else {
    spdlog::info("Loading key file from {}", options.key_file);
    crypto::KeyFile key_file = crypto::KeyFile::CreateFromFile(options.key_file);
    private_keys = key_file.GetPrivateKeys();

    // If the user is passing in keys in order to operate as a validator identity, ensure the
    // hostname has been exposed.
    if (!chain_parameters.local_parameters.advertised_hostname) {
      spdlog::fatal(
          "All validator nodes must have --local-parameters.advertised-hostname set to a hostname "
          "which anybody can use to connect to the protocol and data networks.");
    }
  }
  // This is a metric always set to 1, which has the build version as a label so that we can track
  // the distribution of build versions in our metrics.
  GaugeMetric<std::uint64_t> node_info_metric{
      "node_info",
      {{"version", kBuildVersion},
       {"address", AddressToHexString(private_keys.GetAddress())},
       {"advertised_hostname",
        chain_parameters.local_parameters.advertised_hostname.value_or("")}}};
  node_info_metric.Set(1);

  // Start the metrics server.
  Optional<MonotonicClock::duration> log_metrics_interval;
  if (chain_parameters.local_parameters.log_metrics_interval_ms > 0) {
    log_metrics_interval =
        std::chrono::milliseconds(chain_parameters.local_parameters.log_metrics_interval_ms);
  }
  MetricsServer metrics_server{chain_parameters.local_parameters.metrics_listen_address,
                               chain_parameters.local_parameters.metrics_port, log_metrics_interval,
                               chain_parameters.local_parameters.GetPushMetricsParameters()};

  // Create and run the node.
  {
    Node node{chain_parameters, private_keys};

    // Add an interrupt handler to stop the node.
    static std::binary_semaphore should_quit{0};
    static std::atomic<int> interrupt_count{0};
    auto handle_quit = [](int) {
#ifndef NDEBUG
      // In debug mode, allow the user to interrupt the node multiple times to force quit.
      interrupt_count++;
      if (interrupt_count == 1) {
        spdlog::info("Received interrupt. Starting shutdown. Interrupting again will force quit.");
      } else if (interrupt_count >= 2) {
        spdlog::info("Received 2 interrupts. Force quitting.");
        std::quick_exit(1);
      }
#else
      spdlog::info("Received interrupt. Starting shutdown.");
      ALLOW_UNUSED(interrupt_count);
#endif
      should_quit.release();
    };
    AddTerminateHandler(handle_quit);
    AddInterruptHandler(handle_quit);
    should_quit.acquire();
    spdlog::info("Node shutting down...");
  }
  spdlog::info("Node shutdown successfully");
  return 0;
}

}  // namespace commands
}  // namespace somnia
