#pragma once

#include "somnia/history/log_bloom_filter.h"
#include "somnia/lib/common.h"
#include "somnia/lib/int256.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/state/block.h"
#include "somnia/state/execution_state.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::history {

// This is the historical data stored for each transaction that was successfully paid for, and was
// therefore recorded. The transaction data itself is stored in the `HistoricalTransactionBundle`,
// as the encoded transaction bundle.
struct HistoricalTransactionReceipt {
  TransactionReceipt transaction_receipt;
  // We include the transaction sender so that a reader does not have to run any ECDSA recovery on
  // the transaction.
  Address transaction_sender;
  std::uint64_t paid_transaction_index_in_block;
  std::uint64_t first_log_index_in_block;
  std::uint64_t cumulative_execution_gas_used_in_block;
  // This is optionally filled in for nodes configured to record recordings.
  Optional<smash::LazilyDeserialised<WorldStateRecording>> recording;

  auto CollectProperties() const {
    return smash::Properties(transaction_receipt, transaction_sender,
                             paid_transaction_index_in_block, first_log_index_in_block,
                             cumulative_execution_gas_used_in_block,
                             smash::Tombstone<std::vector<std::uint8_t>>(), recording);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "HistoricalTransaction(transaction_receipt {} "
        "transaction_sender {} transaction_index_in_block {} "
        "first_log_index_in_block {} cumulative_execution_gas_used_in_block {} recording {})",
        transaction_receipt, transaction_sender, paid_transaction_index_in_block,
        first_log_index_in_block, cumulative_execution_gas_used_in_block, recording.has_value());
  }
};

// This is the encoded transaction bundle and executed transaction receipts which are stored in
// the history database, and retrieved with eth_getTransactionByHash and eth_getTransactionReceipt.
//
// One of these is generated for each transaction bundle added to the blockchain, not necessarily
// for every `Transaction`, as some transaction bundles can contain multiple `Transaction`s, such as
// transaction batches.
struct HistoricalTransactionBundle {
  std::vector<std::uint8_t> encoded_transaction_bundle;
  // This is set for all transactions in the bundle that were successfully paid for.
  SmallVector<Optional<HistoricalTransactionReceipt>, 1> transaction_receipts;

  auto CollectProperties() const {
    return smash::Properties(encoded_transaction_bundle, transaction_receipts);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output,
                          "HistoricalTransactionBundle(encoded_transaction_bundle {} "
                          "transaction_receipts {})",
                          encoded_transaction_bundle.size(), transaction_receipts.size());
  }

  template <typename Func>
  void ForEachTransaction(const ChainParameters& chain_parameters,
                          const VersionedProtocolParameters& versioned_parameters,
                          Func&& func) const {
    static_assert(std::is_invocable_v<Func, const TransactionId&, const TransactionView&,
                                      const HistoricalTransactionReceipt&>);

    if (TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle) ==
        TransactionBundleType::SINGLE_TRANSACTION) {
      // This is a single transaction.
      RELEASE_ASSERT(transaction_receipts.size() == 1);
      RELEASE_ASSERT(transaction_receipts[0]);
      const HistoricalTransactionReceipt& transaction_receipt = *transaction_receipts[0];

      // Calculate the transaction ID of this transaction.
      TransactionId transaction_id =
          TransactionBundleDecoder::GetSingleTransactionId(encoded_transaction_bundle);

      // And decode the transaction view.
      TransactionView transaction_view;
      RELEASE_ASSERT(TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
          chain_parameters, versioned_parameters, encoded_transaction_bundle,
          transaction_receipt.transaction_sender, transaction_view));

      // And call the callback.
      func(transaction_id, transaction_view, transaction_receipt);
      return;
    }

    // This is a transaction batch. Decode the transactions in the batch.
    static thread_local std::vector<TransactionView> bundle_transactions;
    bundle_transactions.resize(
        TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle));

    // This must succeed to be in the history.
    RELEASE_ASSERT(TransactionBundleDecoder::DecodeWithoutValidatingTransactionBatch(
        encoded_transaction_bundle, bundle_transactions));

    // Then iterate through the transactions.
    RELEASE_ASSERT(bundle_transactions.size() == transaction_receipts.size());
    for (std::size_t transaction_index = 0; transaction_index < bundle_transactions.size();
         transaction_index++) {
      if (!transaction_receipts[transaction_index]) {
        // This transaction was not paid for so is not included.
        continue;
      }

      // Calculate the transaction ID.
      TransactionId transaction_id =
          TransactionBundleDecoder::GetTransactionBatchTransactionId(
              chain_parameters, encoded_transaction_bundle, transaction_index)
              .value_checked();

      // And fire the callback.
      func(transaction_id, bundle_transactions[transaction_index],
           *transaction_receipts[transaction_index]);
    }
  }

  // This given `transaction_id` must be from this bundle. It will return false if the
  // transaction with the given ID was not paid for, and so was therefore not included in the
  // history.
  bool GetTransaction(const ChainParameters& chain_parameters,
                      const VersionedProtocolParameters& versioned_parameters,
                      const TransactionId& transaction_id, TransactionView& transaction_view,
                      HistoricalTransactionReceipt& transaction_receipt) const {
    if (TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle) ==
        TransactionBundleType::SINGLE_TRANSACTION) {
      // This bundle was a single Ethereum-encoded transaction. Decode the transaction.
      RELEASE_ASSERT(transaction_receipts.size() == 1);
      RELEASE_ASSERT(transaction_receipts[0]);
      transaction_receipt = *transaction_receipts[0];
      bool result = TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
          chain_parameters, versioned_parameters, encoded_transaction_bundle,
          transaction_receipt.transaction_sender, transaction_view);
      RELEASE_ASSERT(result);
      return true;
    }

    // Otherwise this bundle was a transaction batch, containing multiple transactions. The
    // transaction ID contains the transaction index that this ID refers to.
    std::size_t transaction_index =
        TransactionBundleDecoder::GetIndexOfTransactionInBatch(transaction_id);

    if (transaction_index >= transaction_receipts.size()) {
      // This transaction index is outside the range of this bundle.
      return false;
    }

    if (!transaction_receipts[transaction_index]) {
      // This transaction was not paid for so not included in the history.
      return false;
    }

    // Decode the transactions in the batch.
    static thread_local std::vector<TransactionView> bundle_transactions;
    bundle_transactions.resize(
        TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle));
    // This must succeed to be in the history.
    RELEASE_ASSERT(TransactionBundleDecoder::DecodeWithoutValidatingTransactionBatch(
        encoded_transaction_bundle, bundle_transactions));

    // Then find the transaction.
    transaction_view = bundle_transactions[transaction_index];
    transaction_receipt = *transaction_receipts[transaction_index];
    return true;
  }
};

// Somnia executes "privileged" transactions on epoch boundaries, which use the node committee
// contract to move to the next epoch. These are not user-submitted transactions, and contain no
// signatures etc. These are enshrined as part of the protocol. Each `HistoricalLedgerBlock` stores
// the results of these transactions, but they are not exposed via the standard ETH RPCs.
struct PrivilegedTransactionReceipt {
  TransactionOwned transaction;
  TransactionReceipt transaction_receipt;
  WorldStateRecording recording;

  auto CollectProperties() const {
    return smash::Properties(transaction, transaction_receipt, recording);
  }
};

// This is the historical information stored for each ledger block. It includes each historical
// transaction bundle that was executed as part of this block.
struct HistoricalLedgerBlock {
  LedgerBlock ledger_block;
  // We store the historical transaction bundles in their serialised format, to avoid needing to
  // deserialise every transaction bundle every time we want to load a block or transaction.
  std::vector<smash::LazilyDeserialised<HistoricalTransactionBundle>> transaction_bundles;
  // We store all writes made by this block, so that a historical reader can replay blocks without
  // re-executing. This is only set when `enable_historical_state_indices` is true.
  smash::LazilyDeserialised<Optional<WorldStateBlockWrites>> block_writes;
  // The cumulative epoch chain statistics for this block's epoch up to and including this block.
  ChainStatistics cumulative_epoch_statistics;
  // The privileged transactions that were executed at the end of this block.
  std::vector<PrivilegedTransactionReceipt> privileged_transactions;

  auto CollectProperties() const {
    return smash::Properties(ledger_block, transaction_bundles, block_writes,
                             cumulative_epoch_statistics, privileged_transactions);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output, "HistoricalLedgerBlock(ledger_block {} transaction_bundles {} block_writes {})",
        ledger_block, transaction_bundles, block_writes.GetAssumingValid().has_value());
  }

  template <typename Func>
  void ForEachTransaction(const ChainParameters& chain_parameters, Func&& func) const {
    static_assert(
        std::is_invocable_v<Func, const HistoricalTransactionBundle&, const TransactionId&,
                            const TransactionView&, const HistoricalTransactionReceipt&>);

    // Load the versioned parameters for this block.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            ledger_block.consensus_block.block_number);

    // Loop through each transaction bundles, and then through each paid for transaction in each
    // transaction bundle.
    for (auto& transaction_bundle : transaction_bundles) {
      // Iterate through the bundle transactions.
      transaction_bundle.GetAssumingValid().ForEachTransaction(
          chain_parameters, versioned_parameters,
          [&](const TransactionId& transaction_id, const TransactionView& transaction,
              const HistoricalTransactionReceipt& transaction_receipt) {
            func(transaction_bundle.GetAssumingValid(), transaction_id, transaction,
                 transaction_receipt);
          });
    }
  }

  bool operator==(const HistoricalLedgerBlock&) const = default;
};

// Instead of storing the `HistoricalTransactionBundle` for each transaction bundle ID in the
// storage database, we store all of the `HistoricalTransactionBundle`s in the block entry, and then
// store a "pointer" to this information keyed by the transaction bundle ID. This is for two
// reasons:
//
// 1. RocksDB only runs blob compression on a per entry basis, so this allows RocksDB to compress
//    all transaction bundles in a block together.
// 2. The transaction bundle ID is the RocksDB instance with the largest number of keys, so storing
//    small values lets the compaction not have to hit the blob files, making it much faster.
//
struct HistoricalTransactionBundlePointer {
  LedgerBlockNumber block_number;
  std::uint64_t transaction_bundle_index;

  auto CollectProperties() const {
    return smash::Properties(block_number, transaction_bundle_index);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(
        output,
        "HistoricalTransactionBundlePointer(block_number: {}, transaction_bundle_index: {})",
        block_number, transaction_bundle_index);
  }
};

// This represents a filter for logs when using the history reader.
struct LogFilter {
  // If set, the filter will only match logs generated by these accounts.
  Optional<std::vector<Address>> addresses;

  // This is the topic selectors, described in
  // https://docs.alchemy.com/docs/deep-dive-into-eth_getlogs.
  std::vector<Optional<std::vector<Hash>>> topic_selectors;

  bool CouldMatchFilter(const BloomFilter& filter) const {
    return LogBloomFilter::CouldExist<Hash>(filter, topic_selectors);
  }

  bool MatchesLog(const TransactionLog& log) const {
    if (addresses && !VectorContainsElement(*addresses, log.address)) {
      // This log does not match the given address set.
      return false;
    }

    if (UNLIKELY(log.topics.size() < topic_selectors.size())) {
      // This log has fewer topics than the topic selectors, so it does not match.
      return false;
    }

    // Check each of the topic selectors.
    for (std::size_t topic_index = 0; topic_index < topic_selectors.size(); topic_index++) {
      const auto& selector = topic_selectors[topic_index];
      if (!selector) {
        // An empty selector matches all logs.
        continue;
      }

      // Otherwise the selector must contain this topic.
      const Hash& topic = log.topics[topic_index];
      if (!VectorContainsElement(*selector, topic)) {
        return false;
      }
    }

    // All topic selectors match.
    return true;
  }
};

// When we launched TestNet we unfortunately included the serialised
// `HistoricalTransactionBundleResult`s of all transaction bundles in the
// ExecutionBlock::receipts_hash. This effectively made the serialised form of
// `HistoricalTransactionBundleResult` part of the protocol, when really we want to keep that struct
// as a local-only backwards and forwards compatible store of all historical data, and be free to
// change it without a hard fork.
//
// To remain backwards compatible, this struct contains the serialised format of the
// `HistoricalTransactionBundleResult` before we hard forked away from using the serialised format
// in `receipts_hash`. It is important this is never changed.
//
// TODO(squash) delete this when we next wipe testnet.
struct LegacyBlockReceiptTransactionBundleResult {
  // We also need to keep the serialised format of all included types fixed, so we replicate them
  // here.
  struct LegacyTransactionLog {
    Address address;
    DynamicSlab<std::uint8_t> data;
    DynamicSlab<Hash> topics;

    auto CollectProperties() const {
      return smash::Properties(address, data, topics);
    }
  };

  struct LegacyTransactionReceipt {
    std::uint64_t execution_gas_consumed = 0;
    TransactionStatus status = TransactionStatus::SUCCESS;
    Optional<Address> created_contract_address;
    std::vector<LegacyTransactionLog> logs;

    auto CollectProperties() const {
      return smash::Properties(smash::Tombstone<std::uint64_t>(), execution_gas_consumed, status,
                               created_contract_address, logs);
    }
  };

  LedgerBlockNumber block_number;
  std::vector<std::uint8_t> encoded_transaction_bundle;
  Optional<Address> single_transaction_sender;
  std::uint64_t bundle_index_in_block;
  std::uint64_t first_transaction_index_in_block;
  std::uint64_t first_log_index_in_block;
  std::uint64_t cumulative_execution_gas_used_in_block;
  std::vector<Optional<LegacyTransactionReceipt>> transaction_receipts;

  auto CollectProperties() const {
    return smash::Properties(block_number, encoded_transaction_bundle, single_transaction_sender,
                             first_transaction_index_in_block, first_log_index_in_block,
                             cumulative_execution_gas_used_in_block, transaction_receipts,
                             bundle_index_in_block);
  }

  static LegacyBlockReceiptTransactionBundleResult
  FromHistoricalTransactionBundleResult(const HistoricalTransactionBundle& bundle_result,
                                        LedgerBlockNumber block_number,
                                        std::uint64_t bundle_index_in_block) {
    RELEASE_ASSERT(bundle_result.transaction_receipts.size() >= 1);
    LegacyBlockReceiptTransactionBundleResult legacy_result;
    legacy_result.block_number = block_number;
    legacy_result.encoded_transaction_bundle = bundle_result.encoded_transaction_bundle;
    if (TransactionBundleDecoder::GetTransactionBundleType(
            bundle_result.encoded_transaction_bundle) ==
        TransactionBundleType::SINGLE_TRANSACTION) {
      legacy_result.single_transaction_sender =
          bundle_result.transaction_receipts[0]->transaction_sender;
    }
    legacy_result.bundle_index_in_block = bundle_index_in_block;
    legacy_result.first_transaction_index_in_block =
        bundle_result.transaction_receipts[0]->paid_transaction_index_in_block;
    legacy_result.first_log_index_in_block =
        bundle_result.transaction_receipts[0]->first_log_index_in_block;
    legacy_result.cumulative_execution_gas_used_in_block =
        bundle_result.transaction_receipts[0]->cumulative_execution_gas_used_in_block;
    for (const auto& receipt : bundle_result.transaction_receipts) {
      Optional<LegacyTransactionReceipt>& legacy_receipt =
          legacy_result.transaction_receipts.emplace_back();
      if (receipt) {
        legacy_receipt.emplace();
        legacy_receipt->execution_gas_consumed =
            receipt->transaction_receipt.execution_gas_consumed;
        legacy_receipt->status = receipt->transaction_receipt.status;
        legacy_receipt->created_contract_address =
            receipt->transaction_receipt.created_contract_address;
        for (const auto& log : receipt->transaction_receipt.logs) {
          LegacyTransactionLog& legacy_log = legacy_receipt->logs.emplace_back();
          legacy_log.address = log.address;
          legacy_log.data = log.data;
          legacy_log.topics = log.topics;
        }
      }
    }
    return legacy_result;
  }
};

}  // namespace somnia::history