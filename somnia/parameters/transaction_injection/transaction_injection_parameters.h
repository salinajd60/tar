
#pragma once

#include "somnia/lib/common.h"

namespace somnia {

// An TransactionInjection is represented by a set of raw transactions that are injected at a
// specific time (in terms of block number).
struct TransactionInjection {
  using RawTransactions = std::vector<std::string>;

  // Transactions must be injected consecutively at a specified Time, which can be either
  // the start or end of a Consensus block.
  struct Time {
    // The block where transactions are injected.
    LedgerBlockNumber block_number;
    // The bool indicating whether transactions are injected at the start or end of a block.
    bool inject_at_end_of_block;

    // This would enforce strong ordering of Time by block_number. If two injections have equal
    // block_number, inject_at_end_of_block would order start-of-block injections before
    // end-of-block ones, since `false` < `true`.
    auto operator<=>(const Time&) const = default;
    bool operator==(const Time& other) const = default;

    // Define a hasher for this type.
    struct Hasher {
      std::size_t operator()(const Time& time) const {
        std::size_t block_number_hash = std::hash<LedgerBlockNumber>{}(time.block_number);
        std::size_t bool_hash = std::hash<bool>{}(time.inject_at_end_of_block);
        return block_number_hash ^ bool_hash;
      }
    };
  };

  Time time;
  RawTransactions raw_transactions;

  // An TransactionInjection must be uniquely identifiable and comparable by its Time alone.
  bool operator==(const TransactionInjection& other) const {
    return this->time == other.time;
  };
  auto operator<=>(const TransactionInjection& other) const {
    return this->time <=> other.time;
  };
};

struct InjectedTransactionsParameters {
  HELP(
      "These are transactions which are canonically injected to the Somnia backend at the start or "
      "end of certain known block.")
  std::vector<TransactionInjection> scheduled_injections;

  HELP(
      "Path to a file containing additional transaction injections. If set, the injections added "
      "to this file will be added to the protocol, in addition to ones set by the parameters "
      "preset (set via --parameters-preset). This deserialises as a "
      "std::vector<TransactionInjection>.")
  Optional<std::string> additional_injections_file;

  void LoadAdditionalInjectionsFromFileIfPresent();
};

// The following are canonically injected transactions so far.

// Testnet injects the Bottle transactions at the end of block 107'702'999, which applies an
// emergency upgrade to the NodeCommittee contract.
extern const TransactionInjection kTestnetBottleTransactionInjection;
;

}  // namespace somnia
