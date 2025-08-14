#include "somnia/history/historical_state_executor.h"
#include "history_reader.h"

namespace somnia::history {

HistoricalStateExecutor::HistoricalStateExecutor(const ChainParameters& chain_parameters,
                                                 HistoryReader& history_reader,
                                                 StorageDatabase& storage_database,
                                                 const SharedWorldState& shared_world_state)
: chain_parameters{chain_parameters}, history_reader{history_reader} {
  // The final lane must have an infinite block distance to allow all blocks.
  RELEASE_ASSERT(
      !chain_parameters.local_parameters.history_parameters.max_block_distance_for_lanes.empty() &&
      chain_parameters.local_parameters.history_parameters.max_block_distance_for_lanes.back() ==
          std::numeric_limits<std::uint64_t>::max());

  // The lane distances must be sorted.
  RELEASE_ASSERT(std::is_sorted(
      chain_parameters.local_parameters.history_parameters.max_block_distance_for_lanes.begin(),
      chain_parameters.local_parameters.history_parameters.max_block_distance_for_lanes.end()));

  // Create the lanes.
  for (std::size_t lane_index = 0; lane_index <
       chain_parameters.local_parameters.history_parameters.max_block_distance_for_lanes.size();
       lane_index++) {
    Lane& lane = *lanes.emplace_back(std::make_unique<Lane>(fmt::format("lane_{}", lane_index)));
    lane.maximum_block_distance = chain_parameters.local_parameters.history_parameters
                                      .max_block_distance_for_lanes[lane_index];
    lane.historical_reader = shared_world_state.CreateHistoricalReader(storage_database);
    lane.event_loop =
        std::make_unique<event_loop::EventLoop>(fmt::format("hist_state_{}", lane_index));

    // Start the lane tick timer.
    lane.event_loop->SetRepeatedTimer(std::chrono::milliseconds(1),
                                      [this, lane_ptr = &lane] { TickLane(*lane_ptr); });

    // Start the background thread.
    lane.background_thread = std::make_unique<BackgroundThread>(
        fmt::format("hist_state_{}", lane_index),
        [event_loop_ptr = lane.event_loop.get()](const IsRunningFlag& running) {
          event_loop_ptr->BlockingRunEventLoop(running);
        });
  }
}

HistoricalStateExecutor::~HistoricalStateExecutor() {
  // Stop the background threads.
  for (auto& lane : lanes) {
    lane->background_thread.reset();
  }
}

void HistoricalStateExecutor::EnqueueHistoricalStateRequest(
    LedgerBlockNumber ledger_block_number,
    std::function<void(Result<WorldStateHistoricalReader&>)> callback) {
  // Get the latest block number.
  LedgerBlockNumber latest_block_number = history_reader.GetLatestBlockNumber();

  if (ledger_block_number > latest_block_number) {
    // We cannot service requests past the latest block number.
    callback(ResultError{});
    return;
  }

  // Decide on a lane for this request.
  std::uint64_t block_distance_to_latest = latest_block_number - ledger_block_number;
  for (auto& lane : lanes) {
    if (block_distance_to_latest <= lane->maximum_block_distance) {
      // This is our lane.
      if (lane->request_queue.size_approx() >= chain_parameters.local_parameters.history_parameters
                                                   .max_queued_historical_state_requests_per_lane) {
        // The request queue is full.
        callback(ResultError{});
      } else {
        // Queue the request.
        lane->request_queue.enqueue(QueuedRequest{ledger_block_number, std::move(callback)});
        lane->queue_size_metric.Set(lane->request_queue.size_approx());
      }
      return;
    }
  }

  // We should never reach here as the last lane allows all block distances.
  RELEASE_ASSERT(false);
}

void HistoricalStateExecutor::TickLane(Lane& lane) {
  // Load all queued requests and sort them by their block number. We bound by a maximum number of
  // requests here so that we still backpressure onto the queue.
  std::vector<QueuedRequest> ordered_requests;
  {
    QueuedRequest request;
    while (lane.request_queue.try_dequeue(request) &&
           ordered_requests.size() < chain_parameters.local_parameters.history_parameters
                                         .max_historical_state_requests_per_tick) {
      ordered_requests.emplace_back(std::move(request));
    }
  }

  // Then sort them by their block number.
  std::sort(ordered_requests.begin(), ordered_requests.end(), [](const auto& a, const auto& b) {
    return a.ledger_block_number < b.ledger_block_number;
  });

  // Then run each request in block number order.
  for (QueuedRequest& request : ordered_requests) {
    // Bring the historical reader to this block number.
    if (!BringHistoricalReaderToBlock(lane, request.ledger_block_number)) {
      // This block number could not be loaded. Fire the callback with an error and skip.
      request.callback(ResultError{});
      continue;
    }

    // Then fire the callback using the historical reader.
    request.callback(*lane.historical_reader);
  }

  // And update the metrics.
  lane.queue_size_metric.Set(lane.request_queue.size_approx());
  lane.num_requests_metric.Increment(ordered_requests.size());
}

Result<void>
HistoricalStateExecutor::BringHistoricalReaderToBlock(Lane& lane,
                                                      LedgerBlockNumber ledger_block_number) {
  if (lane.historical_reader->GetCurrentlyLoadedBlockNumber() == Optional{ledger_block_number}) {
    // This historical reader is already loaded to this block number.
    return ResultOk{};
  }

  // Load the block.
  HistoricalLedgerBlock requested_block =
      TRY(history_reader.LoadLedgerBlockFromNumber(ledger_block_number));

  // Load the correct snapshot for this block.
  if (!lane.historical_reader->GetCurrentlyLoadedBlockNumber() ||
      (chain_parameters.protocol_parameters.GetMostRecentSnapshotBlockNumberForBlock(
           *lane.historical_reader->GetCurrentlyLoadedBlockNumber()) !=
       chain_parameters.protocol_parameters.GetMostRecentSnapshotBlockNumberForBlock(
           ledger_block_number))) {
    // This block number requires a different snapshot to be loaded to the one currently loaded
    // into the historical reader. Load the snapshot for this block.
    TRY(lane.historical_reader->ResetToSnapshot(
        requested_block.ledger_block.execution_block.state_snapshot_block_number,
        requested_block.ledger_block.execution_block.execution_state_snapshot));
  }

  // Then bring the historical reader to the correct block.
  RELEASE_ASSERT(lane.historical_reader->GetCurrentlyLoadedBlockNumber());
  if (*lane.historical_reader->GetCurrentlyLoadedBlockNumber() >= ledger_block_number) {
    // This historical reader is already past this ledger block. Just unwind the replays to this
    // block number.
    lane.historical_reader->UnwindToBlock(ledger_block_number);
  } else {
    // This historical reader is behind this ledger block. Apply the writes from each missing
    // block to the historical reader.
    lane.block_distance_to_replay_metric.Observe(
        ledger_block_number - *lane.historical_reader->GetCurrentlyLoadedBlockNumber());
    for (LedgerBlockNumber block_number =
             *lane.historical_reader->GetCurrentlyLoadedBlockNumber() + 1;
         block_number <= ledger_block_number; block_number++) {
      const WorldStateBlockWrites& block_writes = TRY(GetBlockWrites(lane, block_number));

      // Apply the block writes to the historical reader.
      lane.historical_reader->ReplayBlock(block_number, block_writes);
    }
  }

  // Load the versioned parameters for this block.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(ledger_block_number);

  // Reset the historical reader block cache.
  lane.historical_reader->chain_state.ResetBlockHashStore();

  // Load the chain state for this block.
  lane.historical_reader->chain_state.SetBlock(
      requested_block.ledger_block.consensus_block,
      GasPriceOracle::GetGasPrice(requested_block.ledger_block.execution_block.execution_gas_price,
                                  versioned_parameters));

  // Load the previous 256 blocks into the chain state for the BLOCKHASH op.
  auto previous_block_hashes = TRY(history_reader.LoadPreviousBlockHashes(ledger_block_number));
  for (const auto& [block_number, block_hash] : previous_block_hashes) {
    lane.historical_reader->chain_state.SetLedgerBlockHash(block_number, block_hash);
  }

  return ResultOk{};
}

// The returned reference is only valid until the next call to `GetBlockWrites` on this lane.
Result<const WorldStateBlockWrites&>
HistoricalStateExecutor::GetBlockWrites(Lane& lane, LedgerBlockNumber ledger_block_number) {
  // Ensure the block writes for this block number are in the cache.
  if (!lane.cached_block_writes.contains(ledger_block_number)) {
    // Load the historical block.
    HistoricalLedgerBlock ledger_block =
        TRY(history_reader.LoadLedgerBlockFromNumber(ledger_block_number));

    if (!ledger_block.block_writes.GetAssumingValid()) {
      // The block had no block writes included.
      return ResultError{};
    }

    // Evict the oldest block number until our cache is under the size limit.
    while (lane.cached_block_writes.size() >
           chain_parameters.local_parameters.history_parameters.max_cached_block_writes_per_lane) {
      lane.cached_block_writes.erase(lane.cached_block_writes.begin());
    }

    // Add the block writes to the lane cache.
    lane.cached_block_writes.emplace(ledger_block_number,
                                     std::move(*ledger_block.block_writes.GetAssumingValid()));
  }

  return lane.cached_block_writes.at(ledger_block_number);
}

}  // namespace somnia::history