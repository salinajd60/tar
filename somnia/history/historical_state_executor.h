#pragma once

#include "history_reader.h"
#include "somnia/history/types.h"

namespace somnia::history {

// The `HistoricalStateExecutor` can be used to enqueue a lambda which is then fired on some
// background thread, taking a `WorldStateHistoricalReader` set up to a specified block
// number. This is used by the API for RPCs that are requesting historical state. This makes sure
// these (potentially slow) historical requests do not block the main API threads, and allows the
// `HistoricalStateExecutor` to re-order and re-schedule the historical requests in a way that
// minimises the work required to setup each `WorldStateHistoricalReader` for each request.
//
// The `HistoricalStateExecutor` works by running multiple separate "lanes", from "slowest" to
// "fastest". Each lane runs a dedicated background thread, and every tick it:
//
// 1. Dequeues all requests to the lane into a single vector.
// 2. Sorts the requests by their block number.
// 3. Iterates through the requests, replaying the appropriate block writes to update the single
//    `WorldStateHistoricalReader` to each request's block, and firing the request lambda.
//
// This minimises the block writes required to replay for each request, as the requests have
// incrementing block numbers.
//
// Requests are assigned to each lane based on how far away from the current block number they are.
// All fast lane requests have a relatively small block range close to the current head, which means
// their block writes are very likely to be cached, and the maximum block range to replay is small.
struct HistoricalStateExecutor {
  HistoricalStateExecutor(const ChainParameters& chain_parameters, HistoryReader& history_reader,
                          StorageDatabase& storage_database,
                          const SharedWorldState& shared_world_state);
  ~HistoricalStateExecutor();

  NON_COPYABLE_OR_MOVABLE(HistoricalStateExecutor);

  // The callback will be fired on an arbitrary `HistoricalStateExecutor` background thread.
  void
  EnqueueHistoricalStateRequest(LedgerBlockNumber ledger_block_number,
                                std::function<void(Result<WorldStateHistoricalReader&>)> callback);

private:
  struct QueuedRequest {
    LedgerBlockNumber ledger_block_number;
    std::function<void(Result<WorldStateHistoricalReader&>)> callback;
  };

  struct Lane {
    std::uint64_t maximum_block_distance = 0;
    OrderedMap<LedgerBlockNumber, WorldStateBlockWrites> cached_block_writes;
    moodycamel::ConcurrentQueue<QueuedRequest> request_queue;
    std::unique_ptr<WorldStateHistoricalReader> historical_reader;
    std::unique_ptr<event_loop::EventLoop> event_loop;
    std::unique_ptr<BackgroundThread> background_thread;
    GaugeMetric<std::uint64_t> queue_size_metric;
    ThreadUnsafeCounterMetric<std::uint64_t> num_requests_metric;
    HistogramMetric<std::uint64_t> block_distance_to_replay_metric;

    Lane(const std::string& lane_metrics_label)
    : queue_size_metric{"historical_state_executor_lane_queue_size", {{"lane", lane_metrics_label}}}
    , num_requests_metric{"historical_state_executor_lane_num_requests",
                          {{"lane", lane_metrics_label}}}
    , block_distance_to_replay_metric{"historical_reader_block_distance_to_replay",
                                      {{"lane", lane_metrics_label}},
                                      {0, 1, 3, 10, 30, 50, 100, 300, 500, 1000, 3000}} {}
  };

  ChainParameters chain_parameters;
  HistoryReader& history_reader;
  std::vector<std::unique_ptr<Lane>> lanes;

  void TickLane(Lane& lane);
  Result<void> BringHistoricalReaderToBlock(Lane& lane, LedgerBlockNumber ledger_block_number);
  // The returned reference is only valid until the next call to `GetBlockWrites` on this lane.
  Result<const WorldStateBlockWrites&> GetBlockWrites(Lane& lane,
                                                      LedgerBlockNumber ledger_block_number);
};

}  // namespace somnia::history