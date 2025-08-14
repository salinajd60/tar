#pragma once

#include "somnia/lib/common.h"

namespace somnia::mempool {

struct MempoolLocalParameters {
  HELP(
      "The mempool will reject any transactions if it has more than this number of transactions in "
      "the pool")
  std::uint64_t max_num_transactions_in_mempool = 100 * 1000;

  HELP(
      "The validator mempool will not add to the non-executable queue if it has more than this "
      "number of transactions.")
  std::uint64_t max_num_transactions_in_non_executable_queue = 50 * 1000;

  HELP(
      "The validator mempool will drop non-executable transactions if the non-executable queue has "
      "more than this number of transactions.")
  std::uint64_t target_num_transactions_in_non_executable_queue = 25 * 1000;

  HELP(
      "The execution core will process this number of non-executable transactions per tick in the "
      "validator pool")
  std::uint64_t max_non_executable_transactions_to_process_per_tick = 16;

  HELP(
      "The non-validator mempool will drop non-executable transactions if it has more than this "
      "number of pending transactions")
  std::uint64_t target_num_transactions_in_non_validator_retry_queue = 50 * 1000;

  HELP(
      "The execution core will process this number of transactions per tick in the non-validator "
      "pool")
  std::uint64_t max_processed_per_tick_in_non_validator_retry_queue = 16;

  HELP("Validator shards will process a maximum of this number of transactions in each tick")
  std::uint64_t max_num_transactions_to_validate_per_shard_tick = 16;

  HELP("Non-validator mempools will retry transactions after this many blocks")
  LedgerBlockNumber non_validator_retry_num_blocks = 16;

  HELP("Transactions with a nonce greater than this amount from the account will be rejected")
  std::uint64_t max_allowed_nonce_gap = 4096;

  HELP(
      "The transaction batcher will not keep more than this number of created transaction batches "
      "in flight")
  std::uint64_t max_in_flight_transaction_batches = 16;
};

}  // namespace somnia::mempool