#pragma once

#include "somnia/lib/common.h"

namespace somnia::history {

struct HistoryParameters {
  HELP(
      "The HistoricalStateExecutor will reject historical request once its queue size exceeds this "
      "amount.")
  std::uint64_t max_queued_historical_state_requests_per_lane = 100'000;

  HELP("The HistoricalStateExecutor will cache this number of block writes in each lane.")
  std::uint64_t max_cached_block_writes_per_lane = 4000;

  HELP("The maximum block distance for each HistoricalStateExecutor lane.")
  std::vector<LedgerBlockNumber> max_block_distance_for_lanes = {
      200, 2000, 10000, 100000, 1000000, 10000000, std::numeric_limits<std::uint64_t>::max()};

  HELP("Each HistoricalStateExecutors lane will process a maximum of this many requests at once.")
  std::uint64_t max_historical_state_requests_per_tick = 16 * 1024;

  HELP("The number of blocks to cache in the historical reader.")
  std::uint64_t max_cached_blocks = 256;
};

}  // namespace somnia::history