#pragma once

#include "somnia/history/history_reader.h"
#include "somnia/parameters/parameters.h"
#include "somnia/storage/storage_database.h"

namespace somnia::api {

// The block label in the ETH JSON API is either a `Quantity` encoded integer block number, or one
// of a set of known labels.
struct BlockLabel {
  enum class LabelType { BLOCK_NUMBER, EARLIEST, LATEST, PENDING, SAFE, FINALISED };
  LabelType label_type = LabelType::LATEST;
  Optional<std::uint64_t> block_number;

  static BlockLabel LatestBlockLabel() {
    BlockLabel label;
    label.label_type = LabelType::LATEST;
    return label;
  }

  static BlockLabel BlockNumberLabel(LedgerBlockNumber block_number) {
    BlockLabel label;
    label.label_type = LabelType::BLOCK_NUMBER;
    label.block_number = block_number;
    return label;
  }

  LedgerBlockNumber ResolveBlockNumber(history::HistoryReader& history_reader) const {
    switch (label_type) {
    case LabelType::BLOCK_NUMBER:
      return *block_number;
    case LabelType::EARLIEST:
      return 0;
    // Somnia has single-slot finality so we use the latest block for all remaining labels.
    default:
      return history_reader.GetLatestBlockNumber();
    }
  }

  static Result<BlockLabel> FromString(std::string_view label_string);
  std::string ToString() const;
};

// Some RPCs accept a block label or a block hash. This handles parsing that.
struct BlockLabelOrHash {
  // Exactly one of these must be set.
  Optional<BlockLabel> block_label;
  Optional<Hash> block_hash;

  BlockLabelOrHash() : block_label{BlockLabel::LatestBlockLabel()} {}
  BlockLabelOrHash(BlockLabel block_label) : block_label{block_label} {}
  BlockLabelOrHash(Hash block_hash) : block_hash{block_hash} {}

  static Result<BlockLabelOrHash> FromString(std::string_view label_string);
  std::string ToString() const;
};

// This is a type which can be completely ommitted, or be an empty list, and still parse the JSON.
using NoRequestParameters = std::optional<std::tuple<int>>;

}  // namespace somnia::api
