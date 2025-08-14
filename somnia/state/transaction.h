#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/int256.h"
#include "somnia/parameters/parameters.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/smash/smash.h"
#include "somnia/state/gas_price_oracle.h"

namespace somnia {

enum class TransactionType {
  STANDARD_TRANSACTION = 0,
  CREATE_CONTRACT = 1,
  ACCOUNT_BLS_LINK = 2,

  kNumValues = 3
};

// Each transaction included in the blockchain can contain one or multiple "transactions atoms"
// that need to be executed. For example, standard Ethereum ECDSA transactions contain one, but a
// TransactionBatch contains multiple.
template <typename DataType>
struct Transaction {
  TransactionType transaction_type;
  Address from;
  std::uint64_t nonce = 0;
  std::uint64_t execution_gas_limit = 0;
  Address to;
  uint256 value = 0;
  DataType data;
  uint256 gas_price_limit = GasPriceOracle::kMaxishGasPrice;

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output,
                          "Transaction(type: {} from: {} nonce: {} execution_gas_limit: {} "
                          ", gas_price_limit: {}, to: {} value: {}, data: {})",
                          transaction_type, from, nonce, execution_gas_limit, gas_price_limit, to,
                          value, ByteSpanConst(data));
  }

  auto CollectProperties() const {
    return smash::Properties(transaction_type, from, nonce, execution_gas_limit, to, value, data,
                             gas_price_limit);
  }

  Transaction() = default;
  Transaction(const Transaction&) = default;
  Transaction(Transaction&&) = default;
  Transaction& operator=(const Transaction&) = default;
  Transaction& operator=(Transaction&&) = default;

  // Add a copy and assignment constructor to create a view from an owned transaction.
  Transaction(const Transaction<std::vector<std::uint8_t>>& other)
    requires(std::is_same_v<DataType, ByteSpanConst>)
  {
    *this = other;
  }

  Transaction& operator=(const Transaction<std::vector<std::uint8_t>>& other)
    requires(std::is_same_v<DataType, ByteSpanConst>)
  {
    transaction_type = other.transaction_type;
    from = other.from;
    nonce = other.nonce;
    execution_gas_limit = other.execution_gas_limit;
    to = other.to;
    value = other.value;
    data = other.data;
    gas_price_limit = other.gas_price_limit;
    return *this;
  }

  bool TransactionIsValid(const ChainParameters& chain_parameters,
                          const VersionedProtocolParameters& versioned_parameters) const {
    // Verify the transaction has enough execution gas limit for the base fee.
    if (execution_gas_limit < GetBaseExecutionGasFee(chain_parameters, versioned_parameters)) {
      return false;
    }

    // Verify the transaction validation gas is low enough, assuming this is ECDSA signed.
    if (GetValidationGasFeeIfECDSASigned(chain_parameters) >
        chain_parameters.protocol_parameters.maximum_validation_gas_per_transaction) {
      return false;
    }

    if (transaction_type == TransactionType::CREATE_CONTRACT &&
        data.size() > chain_parameters.protocol_parameters.maximum_contract_initcode_size) {
      // This transaction is creating a contract and the init-code is too large.
      return false;
    }

    if (nonce == std::numeric_limits<std::uint64_t>::max()) {
      // The transaction nonce is too large, and incrementing it would therefore overflow.
      return false;
    }

    if (execution_gas_limit > kMaxPossibleGas) {
      // This gas limit is above the hardcoded maximum.
      return false;
    }

    // We must ensure that `gas_price_limit * execution_gas_limit + value` does not overflow using
    // 256-bit arithmetic. We know `execution_gas_limit` is bounded by 48 bits (kMaxPossibleGas), so
    // we are well within overflow safe if `gas_price_limit` and `value` are under 2^(256 - 64).
    if (gas_price_limit >= (uint256{1} << 192)) {
      return false;
    }
    if (value >= (uint256{1} << 192)) {
      return false;
    }

    return true;
  }

  std::uint64_t
  GetBaseExecutionGasFee(const ChainParameters& chain_parameters,
                         const VersionedProtocolParameters& versioned_parameters) const {
    std::uint64_t call_data_gas =
        data.size() * versioned_parameters.execution_gas_per_call_data_byte;
    if (LIKELY(transaction_type == TransactionType::STANDARD_TRANSACTION)) {
      return chain_parameters.protocol_parameters.base_transaction_execution_gas + call_data_gas;
    } else if (transaction_type == TransactionType::CREATE_CONTRACT) {
      return chain_parameters.protocol_parameters.base_contract_creation_transaction_execution_gas +
          call_data_gas;
    } else if (transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      return chain_parameters.protocol_parameters.account_link_execution_gas;
    } else {
      DEBUG_ASSERT(false);
      return 0;
    }
  }

  // This is only used when we are testing execution using Ethereum's gas model. This is an
  // implementation of Geth's state_transition.go:IntrinsicGas.
  std::uint64_t GetBaseExecutionGasFeeUnderEthereumGasModel() const {
    std::uint64_t gas = 0;
    if (transaction_type == TransactionType::CREATE_CONTRACT) {
      gas += 53000;
    } else {
      gas += 21000;
    }

    if (data.size() > 0) {
      // Zero and non-zero bytes are priced differently.
      std::uint64_t num_non_zero_bytes = 0;
      for (std::uint8_t byte : data) {
        if (byte != 0) {
          num_non_zero_bytes++;
        }
      }
      gas += num_non_zero_bytes * 16;
      gas += (data.size() - num_non_zero_bytes) * 4;

      // Add the gas for the init-code.
      if (transaction_type == TransactionType::CREATE_CONTRACT) {
        std::uint64_t word_size = (data.size() + 31) / 32;
        gas += word_size * 2;
      }
    }

    // TODO access list gas.
    return gas;
  }

  std::uint64_t GetValidationGasFeeIfECDSASigned(const ChainParameters& chain_parameters) const {
    if (transaction_type == TransactionType::ACCOUNT_BLS_LINK) {
      return chain_parameters.protocol_parameters.account_link_validation_gas;
    } else {
      return chain_parameters.protocol_parameters.ecdsa_validation_gas;
    }
  }

  Transaction<std::vector<std::uint8_t>> ToOwned() const
    requires(std::is_same_v<DataType, ByteSpanConst>)
  {
    Transaction<std::vector<std::uint8_t>> transaction;
    transaction.transaction_type = transaction_type;
    transaction.from = from;
    transaction.nonce = nonce;
    transaction.execution_gas_limit = execution_gas_limit;
    transaction.to = to;
    transaction.value = value;
    transaction.data.assign(data.begin(), data.end());
    transaction.gas_price_limit = gas_price_limit;
    return transaction;
  }
};

using TransactionView = Transaction<ByteSpanConst>;
using TransactionOwned = Transaction<std::vector<std::uint8_t>>;

struct TransactionLog {
  Address address;
  DynamicSlab<std::uint8_t> data;
  DynamicSlab<Hash> topics;

  auto CollectProperties() const {
    return smash::Properties(address, data, topics);
  }

  bool operator==(const TransactionLog&) const = default;

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "TransactionLog(address {} data {} topics {})", address, data,
                          topics);
  }
};

enum class TransactionStatus {
  SUCCESS = 0,
  ERROR_SENDER_ACCOUNT_DOES_NOT_EXIST = 1,
  ERROR_INCORRECT_NONCE = 4,
  ERROR_NOT_ENOUGH_BALANCE = 5,
  ERROR_TOO_LOW_BASE_FEE = 6,
  ERROR_REVERTED = 7,
  SENDER_IS_NOT_AN_EXTERNAL_ACCOUNT = 8,
  INVALID_DATA_CHAIN_BLOCK = 10,
  TRANSACTION_RATE_LIMITED = 11,
  INIT_CODE_TOO_LARGE = 12,
  ERROR_GAS_PRICE_LIMIT_EXCEEDED = 13,
  HISTORICAL_READ_FAILED = 14,

  kNumValues = 15
};

// Once a transaction is executed, it generates a `TransactionReceipt`, which contains all of the
// information about the result of a transaction, including generated logs.
struct TransactionReceipt {
  std::uint64_t execution_gas_consumed = 0;
  TransactionStatus status = TransactionStatus::SUCCESS;
  Optional<Address> created_contract_address;
  DynamicSlab<TransactionLog> logs;

  auto CollectProperties() const {
    return smash::Properties(smash::Tombstone<std::uint64_t>(), execution_gas_consumed, status,
                             created_contract_address, logs);
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output,
                          "TransactionReceipt(execution_gas_consumed {} status {} "
                          "created_contract_address {} logs {})",
                          execution_gas_consumed, status, created_contract_address, logs);
  }

  // If true, this transaction should be included in the LedgerBlock that the transaction appeared
  // in.
  bool TransactionShouldBeRecorded() const {
    // A transaction should only be recorded if it succeeded or the execution reverted itself, as
    // these are both situations where the gas is successfully paid for. For all other reasons, we
    // should not include the transaction in the LedgerBlock (and these are "dropped" during
    // execution).
    return status == TransactionStatus::SUCCESS || status == TransactionStatus::ERROR_REVERTED;
  }

  // This is the data that is included in the block's receipts_hash for the transaction receipt. We
  // include the transaction ID followed by the committed receipt data. We require a hard fork to
  // change this serialised format, which is why we don't use the normal smash serialised format.
  void EncodeCommittedReceiptData(const TransactionId& transaction_id,
                                  smash::CanonicalSmashEncoder& encoder) const {
    // Include the transaction ID which this receipt is for.
    encoder.Write(transaction_id);
    // Include the receipt data.
    encoder.Write(execution_gas_consumed);
    encoder.Write(status);
    encoder.Write(created_contract_address);
    // Then include each log.
    encoder.Write<std::uint64_t>(logs.size());
    for (const auto& log : logs) {
      encoder.Write(log.address);
      encoder.Write(log.data);
      encoder.Write(log.topics);
    }
  }

  bool operator==(const TransactionReceipt&) const = default;
};

// Ethereum uses a specific instantiation of a bloom filter when returning log information from it's
// API. We include the same bloom information in our API responses.
//
// Ethereum bloom filters are 2048 bits, and arbitrary input data can be added, with 3 bits set,
// whose indices are taken from the first set of 11-bits of the Keccak256 of the input.
//
// Relevant code is in L139 of go-ethereum:/core/types/bloom9.go
struct EthereumBloomFilter {
  void AddTransactionLog(const TransactionLog& log) {
    Add(log.address);
    for (const Hash& topic : log.topics) {
      Add(topic);
    }
  }

  void Add(ByteSpanConst data) {
    // Keccak256 hash the input data.
    Hash hash = Keccak256::HashData(data);

    // Each of the three bit indices is stored in big-endian in two bytes of the hash, modulo 2048.
    for (std::size_t hash_index = 0; hash_index < 3; hash_index++) {
      std::uint16_t bit_index = (hash[2 * hash_index] << 8) | hash[2 * hash_index + 1];
      bit_index = bit_index % 2048;
      bloom_data[256 - 1 - (bit_index / 8)] |= 1ull << (bit_index % 8);
    }
  }

  ByteSpanConst GetBloomFilterData() const {
    return bloom_data;
  }

  static EthereumBloomFilter FromArray(std::array<std::uint8_t, 256>&& bloom_data) {
    EthereumBloomFilter bloom;
    bloom.bloom_data = std::move(bloom_data);
    return bloom;
  }

  bool operator==(const EthereumBloomFilter& other) const = default;

private:
  std::array<std::uint8_t, 256> bloom_data = {};
};

// Somnia doesn't currently support access lists, but tests which use Etheruem's gas model do (e.g.
// in the EthereumStorageGasManager).
struct EthereumAccessList {
  std::vector<Address> addresses;
  std::vector<std::pair<Address, uint256>> storage_slots;
};

}  // namespace somnia