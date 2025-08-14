#pragma once

#include "somnia/api/api_common.h"
#include "somnia/api/api_encoding_impl.h"
#include "somnia/history/types.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/json.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/mempool/mempool_common.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/execution_state.h"

namespace somnia::api {

struct APIEthTransactionRequest {
  std::optional<Address> from;
  std::optional<Address> to;
  std::optional<json::Quantity<std::uint64_t>> gas;
  std::optional<json::Quantity<uint256>> value;
  // go-ethereum accepts the data as "input" or "data". See
  // https://github.com/ethereum/go-ethereum/issues/15628.
  std::optional<json::HexEncodedBytes> input;
  std::optional<json::HexEncodedBytes> data;

  TransactionOwned GetTransaction(const ChainParameters& chain_parameters) const;
  TransactionOwned GetTransactionForEstimateGas(const ChainParameters& chain_parameters) const;
  // Creates an `APIEthTransactionRequest` that owns its own memory.
  static APIEthTransactionRequest OwnedFromTransactionView(const TransactionView& transaction_view);
};

struct APIEthStateOverrides {
  std::optional<json::Quantity<uint256>> balance;
  std::optional<json::Quantity<std::uint64_t>> nonce;
  std::optional<json::HexEncodedBytes> code;
  std::optional<std::map<json::FixedData<Hash>, Hash>> state;
  std::optional<std::map<json::FixedData<Hash>, Hash>> stateDiff;
};

using APIEthStateOverrideSet = std::map<json::FixedData<Address>, APIEthStateOverrides>;

RPCResult<SimulatorStateOverrides>
OverrideSetToSimulationParameters(const APIEthStateOverrideSet& overrides);

struct APIEthTransaction {
  Hash blockHash;
  json::Quantity<LedgerBlockNumber> blockNumber;
  Address from;
  std::optional<Address> to;
  json::Quantity<std::uint64_t> gas;
  json::Quantity<uint256> gasPrice;
  Hash hash;
  json::HexEncodedBytes input;
  json::Quantity<std::uint64_t> nonce;
  json::Quantity<std::uint64_t> transactionIndex;
  json::Quantity<uint256> value;
  json::Quantity<std::uint64_t> type;
  json::Quantity<uint256> chainId;
  json::Quantity<std::uint64_t> v;
  json::Quantity<uint256> r;
  json::Quantity<uint256> s;
  // These fields are only added if the transaction is of the appropriate Ethereum transaction type.
  json::OmitEmptyOptional<json::Quantity<uint256>> maxPriorityFeePerGas;
  json::OmitEmptyOptional<json::Quantity<uint256>> maxFeePerGas;

  static APIEthTransaction
  FromHistoricalTransaction(const ChainParameters& chain_parameters,
                            const TransactionId& transaction_id, const LedgerBlock& block,
                            const history::HistoricalTransactionBundle& bundle,
                            const TransactionView& transaction,
                            const history::HistoricalTransactionReceipt& transaction_receipt);

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "{}", json::SerialiseJSONPretty(*this));
  }

  bool operator==(const APIEthTransaction& other) const = default;
};

struct APIEthTransactionReceiptLog {
  Address address;
  std::vector<Hash> topics;
  json::HexEncodedBytes data;
  json::Quantity<LedgerBlockNumber> blockNumber;
  Hash transactionHash;
  json::Quantity<std::uint64_t> transactionIndex;
  Hash blockHash;
  json::Quantity<std::uint64_t> logIndex;

  bool operator==(const APIEthTransactionReceiptLog& other) const = default;
};

struct APIEthTransactionReceipt {
  Hash transactionHash;
  json::Quantity<std::uint64_t> transactionIndex;
  Hash blockHash;
  json::Quantity<LedgerBlockNumber> blockNumber;
  Address from;
  std::optional<Address> to;
  json::Quantity<std::uint64_t> cumulativeGasUsed;
  json::Quantity<std::uint64_t> gasUsed;
  std::optional<Address> contractAddress;
  json::Quantity<std::size_t> type;
  json::Quantity<std::size_t> status;
  EthereumBloomFilter logsBloom;
  std::vector<APIEthTransactionReceiptLog> logs;
  json::Quantity<uint256> effectiveGasPrice;

  static APIEthTransactionReceipt
  FromHistoricalTransaction(const ChainParameters& chain_parameters,
                            const TransactionId& transaction_id, const LedgerBlock& block,
                            const history::HistoricalTransactionBundle& bundle,
                            const TransactionView& transaction,
                            const history::HistoricalTransactionReceipt& transaction_receipt);

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "{}", json::SerialiseJSONPretty(*this));
  }

  bool operator==(const APIEthTransactionReceipt& other) const = default;
};

struct APIEthBlockData {
  Hash hash;
  Hash parentHash;
  Hash sha3Uncles;
  Address miner;
  Hash stateRoot;
  Hash transactionsRoot;
  Hash receiptsRoot;
  EthereumBloomFilter logsBloom;
  json::Quantity<std::uint64_t> difficulty;
  json::Quantity<LedgerBlockNumber> number;
  json::Quantity<std::uint64_t> gasLimit;
  json::Quantity<std::uint64_t> gasUsed;
  json::Quantity<uint256> baseFeePerGas;
  json::Quantity<UnixTimestampMillis> timestamp;
  json::Quantity<std::uint64_t> size;
  json::HexEncodedBytes extraData;
  Hash mixHash;
  std::array<std::uint8_t, 8> nonce;
  std::optional<json::JSONVariant<std::vector<TransactionId>, std::vector<APIEthTransaction>>>
      transactions;

  enum class TransactionLoadingMode {
    kNone,
    kTransactionIds,
    kFullTransactions,
  };

  static APIEthBlockData FromLedgerBlock(const ChainParameters& chain_parameters,
                                         const history::HistoricalLedgerBlock& block,
                                         TransactionLoadingMode transaction_loading_mode);

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "{}", json::SerialiseJSONPretty(*this));
  }

  bool operator==(const APIEthBlockData&) const = default;
};

struct APIEthNewHead {
  Hash parentHash;
  Hash sha3Uncles;
  Address miner;
  Hash stateRoot;
  Hash transactionsRoot;
  Hash receiptsRoot;
  EthereumBloomFilter logsBloom;
  json::Quantity<std::uint64_t> difficulty;
  json::Quantity<LedgerBlockNumber> number;
  json::Quantity<std::uint64_t> gasLimit;
  json::Quantity<std::uint64_t> gasUsed;
  json::Quantity<uint256> baseFeePerGas;
  json::Quantity<UnixTimestampMillis> timestamp;
  json::HexEncodedBytes extraData;

  static APIEthNewHead FromLedgerBlock(const ChainParameters& chain_parameters,
                                       const LedgerBlock& ledger_block);
};

struct APIEthFeeHistory {
  json::Quantity<LedgerBlockNumber> oldestBlock;
  std::vector<json::Quantity<uint256>> baseFeePerGas;
  std::vector<json::Quantity<uint256>> baseFeePerBlobGas;
  std::vector<double> gasUsedRatio;
  std::vector<double> blobGasUsedRatio;
  std::vector<std::vector<json::Quantity<uint256>>> reward;

  // Note this function assumes blocks is sorted by block number - i.e. blocks[0] has the smallest
  // block number.
  static APIEthFeeHistory FromBlocks(const ChainParameters& chain_parameters,
                                     const std::vector<history::HistoricalLedgerBlock>& blocks,
                                     const std::vector<double>& reward_percentiles);
};

inline RPCError GetExecutionRPCError(TransactionStatus status, ByteSpanConst returned_data) {
  switch (status) {
  case TransactionStatus::ERROR_SENDER_ACCOUNT_DOES_NOT_EXIST: {
    return RPCError("sender_does_not_exist");
  }
  case TransactionStatus::ERROR_INCORRECT_NONCE: {
    return RPCError("incorrect_nonce");
  }
  case TransactionStatus::ERROR_NOT_ENOUGH_BALANCE: {
    return RPCError("not_enough_balance");
  }
  case TransactionStatus::ERROR_TOO_LOW_BASE_FEE: {
    return RPCError("too_low_base_fee");
  }
  case TransactionStatus::ERROR_REVERTED: {
    // Include return data for reverted transaction.
    return RPCError("execution reverted", BytesToHex(returned_data), 3);
  }
  case TransactionStatus::INVALID_DATA_CHAIN_BLOCK: {
    return RPCError("invalid_data_chain");
  }
  case TransactionStatus::HISTORICAL_READ_FAILED: {
    return RPCError::ShouldProxy("historical read failed");
  }
  case TransactionStatus::SUCCESS:
    DEBUG_ASSERT(false);
  default:
    return RPCError("unknown");
  }
}

inline RPCError GetMempoolSubmissionError(mempool::MempoolStatusCode status) {
  switch (status) {
  case mempool::MempoolStatusCode::NONCE_TOO_SMALL: {
    return RPCError("nonce too low", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::NONCE_TOO_LARGE: {
    return RPCError("nonce too high", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::NONCE_NOT_CLOSE_ENOUGH: {
    return RPCError("nonce not close enough", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::ACCOUNT_DOES_NOT_EXIST: {
    return RPCError("account does not exist", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::INSUFFICIENT_BALANCE: {
    return RPCError("insufficient balance", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::GAS_PRICE_BELOW_BASE_FEE: {
    return RPCError("gas price below base fee", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::GAS_PRICE_BELOW_DYNAMIC_FEE: {
    return RPCError("gas price below dynamic fee", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::INVALID_TRANSACTION: {
    return RPCError("invalid transaction", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::INVALID_SIGNATURE: {
    return RPCError("invalid signature", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::MEMPOOL_FULL: {
    return RPCError("mempool full", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::ACCOUNT_ALREADY_LINKED: {
    return RPCError("account already linked", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::ACCOUNT_NOT_LINKED: {
    return RPCError("account not linked", std::nullopt, kJSONRPCInvalidInput);
  }
  case mempool::MempoolStatusCode::HAS_IN_FLIGHT_TRANSACTIONS: {
    return RPCError("has in flight_transactions", std::nullopt, kJSONRPCInvalidInput);
  }
  default:
    return RPCError("unknown", std::nullopt, kJSONRPCInvalidInput);
  }
}

}  // namespace somnia::api