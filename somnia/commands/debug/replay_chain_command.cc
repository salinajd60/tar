#include "somnia/commands/debug/replay_chain_command.h"
#include "somnia/api/api_client.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/api/api_encoding.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/api/handlers/eth_api_types.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/node/node.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/block.h"
#include "somnia/storage/storage_database.h"
#include "somnia/test/common.h"
#include "somnia/transport/metrics_server.h"

#include <variant>

namespace somnia {
namespace commands {

CLI::App* ReplayChainCommand::Configure(CLI::App& app) {
  auto* cmd = app.add_subcommand("replay", "Replay a Somnia node from a specific epoch");

  cmd->add_option("--starting-epoch", options.epoch_to_start_from,
                  "The epoch to start replay from. Defaults to 0.");
  cmd->add_option("--end-epoch", options.epoch_to_end_on,
                  "The epoch to end the replay on. Defaults to the latest epoch on Testnet - 5.");
  cmd->add_option("--rpc-websocket-url", options.rpc_websocket_url,
                  "The production RPC websocket URL to query chain information from.");
  cmd->add_option("--timeout-seconds", options.timeout,
                  "The duration to replay the chain for before timing out. Defaults to one hour.")
      ->default_val(3600);
  cmd->add_option("--skip-history-data", options.skip_history_data,
                  "If true the replay will not generate history data.");
  cmd->add_option("--pre-download-replay-archives", options.pre_download_replay_archives,
                  "If true the replay will run ahead to download the replay archives.");
  // Add the ChainParameter command line flags.
  chain_parameter_flags_registry.RegisterAllFlags(*cmd, "testnet");
  return cmd;
}

void BootstrapMissingDelayBlocks(LedgerBlockNumber ledger_block_number_to_start_from,
                                 api::APIClient& api_client,
                                 const ChainParameters& chain_parameters) {
  if (ledger_block_number_to_start_from == 0) {
    // This is the genesis block, nothing to bootstrap.
    return;
  }

  // Set up the storage database.
  StorageDatabase storage_database{
      chain_parameters.local_parameters.storage_database_directory,
      {chain_parameters.protocol_parameters.storage_database_protocol_parameters,
       chain_parameters.local_parameters.storage_database_local_parameters},
      false};

  // In order to replay from the starting ledger block, we need the previous
  // `ledger_block_commit_delay` blocks to be available locally in storage db. This should be
  // included in the storage archive in future, but for now we can best effort fill this in via the
  // RPC.
  for (LedgerBlockNumber block_number = ledger_block_number_to_start_from - 1;
       block_number >= ledger_block_number_to_start_from -
           chain_parameters.protocol_parameters.ledger_block_commit_delay - 1;
       block_number--) {
    auto block_header_result = api_client.BlockingRunRequest<api::APIGetHeaderByNumberRPCHandler>(
        api::BlockLabel{api::BlockLabel::LabelType::BLOCK_NUMBER, block_number});

    if (!block_header_result) {
      spdlog::fatal("Failed to request block header {} from the API.", block_number);
    }

    // Load the block fields required for consensus.
    const api::APIEthBlockData& block_header = **block_header_result;
    LedgerBlock block;
    block.ledger_block_hash = block_header.hash;
    block.parent_ledger_block_hash = block_header.parentHash;
    block.consensus_block.block_number = block_header.number;
    block.consensus_block.timestamp = block_header.timestamp;

    // And set it in the storage database on the block hash key.
    storage_database.SetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH,
                                block.ledger_block_hash),
        block);
  }
}

int ReplayChainCommand::Execute(const CLI::App* app) {
  // Load chain parameters from CLI.
  ChainParameters chain_parameters = chain_parameter_flags_registry.LoadParametersFromFlags(*app);

  // Set a replay related metrics ID, if it was not set over the command line.
  if (chain_parameters.local_parameters.metrics_node_id.empty()) {
    chain_parameters.local_parameters.metrics_node_id =
        fmt::format("development-replay-{}", TimePointToUnixSeconds(RealClock::now()));
  }

  // Start the metrics server locally, including pushing to the metrics infra.
  MetricsServer metrics_server{chain_parameters.local_parameters.metrics_listen_address,
                               chain_parameters.local_parameters.metrics_port, std::nullopt,
                               chain_parameters.local_parameters.GetPushMetricsParameters()};

  // Fetch the latest block height on the live network.
  std::unique_ptr<event_loop::EventLoop> prod_api_event_loop =
      std::make_unique<event_loop::EventLoop>("replay_prod_client");
  api::APIClientParameters api_client_parameters;
  std::unique_ptr<api::APIClient> production_api_client = std::make_unique<api::APIClient>(
      api_client_parameters, *prod_api_event_loop, options.rpc_websocket_url);
  auto latest_block_number =
      production_api_client->BlockingRunRequest<api::APIBlockNumberRPCHandler>({});

  // Calculate the latest epoch from the latest block number.
  EpochNumber latest_epoch_number =
      chain_parameters.protocol_parameters.GetBlockEpochNumber(latest_block_number->value);

  // Convert the relative epochs to absolute values. A relative value means that distance from the
  // latest.
  if (options.epoch_to_start_from < 0) {
    options.epoch_to_start_from =
        static_cast<std::int64_t>(latest_epoch_number) + options.epoch_to_start_from;
    options.epoch_to_start_from = std::max<std::int64_t>(options.epoch_to_start_from, 0);
  }
  if (options.epoch_to_end_on < 0) {
    options.epoch_to_end_on =
        static_cast<std::int64_t>(latest_epoch_number) + options.epoch_to_end_on;
    options.epoch_to_end_on = std::max<std::int64_t>(options.epoch_to_end_on, 0);
  }

  // Move the starting epoch to a startable epoch boundary where we know we have an epoch archive.
  //
  // We only store snapshots for the last block of every fresh_startup_epoch_interval epochs.
  // If epoch_to_start_from is on that interval boundary, we must move one interval down to also
  // include that epoch's transactions in the replay.
  if (options.epoch_to_start_from > 0) {
    options.epoch_to_start_from = chain_parameters.local_parameters.fresh_startup_epoch_interval *
            ((options.epoch_to_start_from - 1) /
             chain_parameters.local_parameters.fresh_startup_epoch_interval) +
        1;
  }

  // We cap the replay until five epochs from latest, to be sure the archives have been uploaded.
  RELEASE_ASSERT(latest_epoch_number >= 5);
  EpochNumber epoch_number_to_run_to = latest_epoch_number - 5;

  // Then we take the CLI end epoch into account.
  epoch_number_to_run_to = std::min<EpochNumber>(epoch_number_to_run_to, options.epoch_to_end_on);

  LedgerBlockNumber ledger_block_number_to_run_to =
      chain_parameters.protocol_parameters.GetLastBlockInEpoch(epoch_number_to_run_to);
  chain_parameters.local_parameters.stop_at_block_number = ledger_block_number_to_run_to;

  // Then get the starting epoch from the CLI.
  if (options.epoch_to_start_from >= epoch_number_to_run_to) {
    spdlog::fatal("Starting epoch {} must be lower than ending epoch {}.",
                  options.epoch_to_start_from, epoch_number_to_run_to);
    return 1;
  }

  LedgerBlockNumber ledger_block_number_to_start_from;
  if (options.epoch_to_start_from == 0) {
    // We are starting from epoch 0, therefore we need to get the genesis block.
    ledger_block_number_to_start_from = 0;
  } else {
    // We must start from the last block of the prior epoch.
    ledger_block_number_to_start_from =
        chain_parameters.protocol_parameters.GetLastBlockInEpoch(options.epoch_to_start_from - 1);
  }

  // Download the starting block in order to get the starting block hash.
  auto starting_block =
      production_api_client->BlockingRunRequest<api::APIGetBlockByNumberRPCHandler>(
          api::BlockLabel::BlockNumberLabel(ledger_block_number_to_start_from));
  if (!starting_block) {
    spdlog::fatal("Failed to get starting block {}: {}", ledger_block_number_to_start_from,
                  starting_block.error());
  }
  chain_parameters.local_parameters.bootstrap_parameters.explicit_starting_block_hash =
      starting_block.value()->hash;

  // Download the genesis block in order to get the genesis block hash.
  auto genesis_block =
      production_api_client->BlockingRunRequest<api::APIGetBlockByNumberRPCHandler>(
          api::BlockLabel::BlockNumberLabel(0));
  if (!genesis_block) {
    spdlog::fatal("Failed to get genesis block: {}", genesis_block.error());
  }
  chain_parameters.local_parameters.bootstrap_parameters.explicit_genesis_block_hash =
      genesis_block.value()->hash;

  spdlog::info("Starting replay from epoch {} block {} to epoch {} block {} with a timeout of {}.",
               options.epoch_to_start_from, starting_block.value()->hash, epoch_number_to_run_to,
               ledger_block_number_to_run_to, options.timeout.value_or(std::chrono::seconds(0)));

  // Make sure this has the archive URL enabled, as this is used to replay the chain without
  // connecting to any peers.
  RELEASE_ASSERT(chain_parameters.local_parameters.storage_database_local_parameters.archive_url);

  // Create some random private keys to use for this node's identity.
  crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateRandomKeys();

  // Stop the node connecting to any peers. We use the archive information to replay the chain
  // instead.
  chain_parameters.local_parameters.connect_to_peers = false;

  // Use a stable storage database path, so that the data gets re-used and cached between runs.
  chain_parameters.local_parameters.storage_database_directory = "/tmp/somnia_replay";

  // Configure the consensus manager to check for PBFT finalised receipts downloaded
  // from the archives every tick, so that we speed up the replay.
  chain_parameters.local_parameters.consensus_manager_heartbeat_interval =
      std::chrono::microseconds(1);

  // Disable validating the storage archives as it is expensive to run and this is a test tool.
  chain_parameters.local_parameters.storage_database_local_parameters.validate_storage_archives =
      false;

  // Disable saving the state snapshots to the storage database, as they are not required for replay
  // and slow down the snapshotting significantly.
  chain_parameters.local_parameters.world_state_local_parameters.singleton_state_parameters
      .save_snapshots_to_storage_database = false;
  chain_parameters.local_parameters.world_state_local_parameters.account_state_parameters
      .save_snapshots_to_storage_database = false;
  chain_parameters.local_parameters.world_state_local_parameters.contract_storage_parameters
      .save_snapshots_to_storage_database = false;
  chain_parameters.local_parameters.world_state_local_parameters.cabinet_parameters
      .save_snapshot_to_storage_database = false;

  // Cause Cuthbert to fatally shut down the node if it detects a divergence, so that the replay
  // fails.
  chain_parameters.local_parameters.cuthbert_parameters.fatally_exit_on_divergence = true;

  // Potentially skip saving history data for faster replays. This is default left on as its useful
  // when debugging locally, but is disabled in CI.
  chain_parameters.local_parameters.save_history_data = !options.skip_history_data;

  // And fill any missing blocks we might need for replaying the node, which are missing from the
  // storage archive.
  // TODO: Remove this once we've re-uploaded all of our snapshot archive backlog.
  BootstrapMissingDelayBlocks(ledger_block_number_to_start_from, *production_api_client,
                              chain_parameters);

  // Create a node.
  Node node{chain_parameters, private_keys};

  // We then run a separate thread which just runs through each epoch and requests the replay
  // storage archive for that epoch. This accelerates the replay as it effectively downloads the
  // required data before the replay needs it, and stops the replay having to wait on epoch
  // boundaries for the appropriate data to download. Note that this is a best effort optimisation
  // and the consensus manager still downloads the storage archives itself.
  BackgroundThread archive_download_thread{
      "archive_dl", [&](IsRunningFlag& running) {
        if (!options.pre_download_replay_archives) {
          // The replay is configured to not pre-download replay archives.
          return;
        }

        // We only start the replay downloads once the replay has made non-zero progress, indicating
        // the starting snapshot has successfully downloaded and the replay has started.
        while (node.GetStorageDatabase()
                       .GetSmashData<LedgerBlockNumber>(
                           StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER))
                       .value_or(0) <= ledger_block_number_to_start_from &&
               running) {
          spdlog::info(
              "Replay command waiting for node to make progress before starting replay archive "
              "downloading");
          std::this_thread::sleep_for(std::chrono::seconds(2));
        }

        for (EpochNumber epoch_number = options.epoch_to_start_from;
             epoch_number <= epoch_number_to_run_to && running; epoch_number++) {
          spdlog::info("Replay command downloading storage archive for epoch {}", epoch_number);

          // Wait until there are under 4 requests being downloaded, so as to not overwhelm the GCP
          // bucket or node.
          while (node.GetStorageDatabase().GetNumInFlightStorageArchiveRequests() >= 4) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }

          // The storage archives are keyed by the final ledger block in each epoch, so calculate
          // this block number.
          LedgerBlockNumber final_ledger_block_number =
              chain_parameters.protocol_parameters.GetLastBlockInEpoch(epoch_number);

          // Download this block via the RPC node.
          auto final_block =
              production_api_client->BlockingRunRequest<api::APIGetBlockByNumberRPCHandler>(
                  api::BlockLabel::BlockNumberLabel(final_ledger_block_number));
          if (!final_block) {
            // This block failed to download. Skip to the next epoch.
            spdlog::warn("Replay command failed to download block {}: {}",
                         final_ledger_block_number, final_block.error());
            continue;
          }

          if (!*final_block) {
            // This block is missing. Skip to the next epoch in case the RPC node does not have the
            // full block history.
            spdlog::warn("Replay command missing block {}", final_ledger_block_number);
            continue;
          }

          // And request the replay storage archive for this epoch. We don't count failures with
          // these requests as they are best effort and we don't want to stop the replay if one of
          // them fails.
          node.GetStorageDatabase().RequestStorageArchive("replay", (*final_block)->hash, false);
        }
      }};

  // And run the node until we reach the target block, or a timeout is reached, or any archive
  // request failed.
  auto start_time = MonotonicClock::now();
  while (node.NodeShouldContinueRunning()) {
    std::this_thread::sleep_for(std::chrono::seconds(1));

    if (options.timeout && MonotonicClock::now() > start_time + *options.timeout) {
      spdlog::error("Replay timed out after {}.", *options.timeout);
      std::quick_exit(2);
    }

    if (node.GetStorageDatabase().GetNumStorageArchiveRequestFailures() > 0) {
      spdlog::fatal("A storage archive request has failed, meaning the node will never progress.");
    }
  }

  spdlog::info("Replay finished successfully.");
  return 0;
}

}  // namespace commands
}  // namespace somnia
