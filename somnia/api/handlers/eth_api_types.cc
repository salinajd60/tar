#include "somnia/api/handlers/eth_api_types.h"
#include "somnia/lib/common_basic.h"
#include "somnia/state/transaction.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::api {

TransactionOwned
APIEthTransactionRequest::GetTransaction(const ChainParameters& chain_parameters) const {
  // Create the Transaction from this request.
  TransactionOwned transaction;
  transaction.from = from ? *from : ZeroAddress();
  transaction.nonce = 0;
  transaction.execution_gas_limit = gas
      ? gas->val()
      : chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit;
  transaction.to = to ? *to : ZeroAddress();
  transaction.value = value ? value->val() : 0;
  if (input) {
    transaction.data.assign(input->data.begin(), input->data.end());
  } else if (data) {
    transaction.data.assign(data->data.begin(), data->data.end());
  }

  // Clamp the gas limit.
  if (transaction.execution_gas_limit >
      chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit) {
    transaction.execution_gas_limit =
        chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit;
  }

  if (to.has_value()) {
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
  } else {
    transaction.transaction_type = TransactionType::CREATE_CONTRACT;
  }

  return transaction;
}

TransactionOwned APIEthTransactionRequest::GetTransactionForEstimateGas(
    const ChainParameters& chain_parameters) const {
  TransactionOwned transaction = GetTransaction(chain_parameters);
  // For eth_estimateGas, if the gas provided was 0, we treat this as having the maximum limit.
  if (transaction.execution_gas_limit == 0) {
    transaction.execution_gas_limit =
        chain_parameters.local_parameters.api_parameters.maximum_rpc_execution_gas_limit;
  }
  return transaction;
}

APIEthTransactionRequest
APIEthTransactionRequest::OwnedFromTransactionView(const TransactionView& transaction_view) {
  APIEthTransactionRequest eth_transaction;

  eth_transaction.from = transaction_view.from;
  eth_transaction.to = transaction_view.to;
  eth_transaction.gas = transaction_view.execution_gas_limit;
  eth_transaction.value = transaction_view.value;
  // we opt to use 'data' instead of 'input'
  eth_transaction.input = std::nullopt;
  eth_transaction.data.emplace(json::HexEncodedBytes::FromSpan(transaction_view.data));

  return eth_transaction;
}

RPCResult<SimulatorStateOverrides>
OverrideSetToSimulationParameters(const APIEthStateOverrideSet& overrides) {
  SimulatorStateOverrides parameters;

  parameters.account_state_overrides.reserve(overrides.size());

  for (const auto& [account_address_, json_override] : overrides) {
    const Address& account_address = account_address_.value;

    SimulatorAccountStateOverrides account_override;
    if (json_override.balance.has_value()) {
      account_override.balance.emplace(*json_override.balance);
    }
    if (json_override.code.has_value()) {
      ByteSpanConst src_code = json_override.code->data;
      std::vector<std::uint8_t>& dst_code = account_override.code.emplace();
      dst_code.insert(dst_code.begin(), src_code.begin(), src_code.end());
    }
    if (json_override.nonce.has_value()) {
      account_override.nonce.emplace(*json_override.nonce);
    }

    Optional<const std::map<json::FixedData<Hash>, Hash>&> state_to_apply;
    if (json_override.stateDiff.has_value() && json_override.state.has_value()) {
      return RPCError("account has both 'state' and 'stateDiff'");
    } else if (json_override.stateDiff.has_value()) {
      state_to_apply.emplace(*json_override.stateDiff);
    } else if (json_override.state.has_value()) {
      // If the user provides 'state' instead of 'stateDiff', then this object contains the entire
      // state, so we need to zero out the state.
      account_override.clear_state = true;
      state_to_apply.emplace(*json_override.state);
    }

    if (state_to_apply.has_value()) {
      for (const auto& [key, value] : *state_to_apply) {
        account_override.state.emplace(Uint256FromHash(key.value), Uint256FromHash(value));
      }
    }

    parameters.account_state_overrides.emplace(account_address, account_override);
  }

  return parameters;
}

APIEthTransaction APIEthTransaction::FromHistoricalTransaction(
    const ChainParameters& chain_parameters, const TransactionId& transaction_id,
    const LedgerBlock& block, const history::HistoricalTransactionBundle& bundle,
    const TransactionView& transaction,
    const history::HistoricalTransactionReceipt& transaction_receipt) {
  // Build the transaction data.
  APIEthTransaction eth_transaction;

  // Load the versioned parameters.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          block.consensus_block.block_number);

  // We use the transaction ID as the transaction hash.
  eth_transaction.hash = transaction_id;
  eth_transaction.gasPrice =
      GasPriceOracle::GetGasPrice(block.execution_block.execution_gas_price, versioned_parameters);

  // Add in the information about the block.
  eth_transaction.blockHash = block.ledger_block_hash;
  eth_transaction.blockNumber = block.consensus_block.block_number;

  // Add in the information about the transaction.
  eth_transaction.from = transaction.from;
  if (transaction.transaction_type != TransactionType::CREATE_CONTRACT) {
    eth_transaction.to = transaction.to;
  }
  eth_transaction.gas = transaction.execution_gas_limit;
  eth_transaction.input = json::HexEncodedBytes::FromSpan(transaction.data);
  eth_transaction.nonce = transaction.nonce;
  eth_transaction.value = transaction.value;
  eth_transaction.transactionIndex = transaction_receipt.paid_transaction_index_in_block;
  eth_transaction.chainId = chain_parameters.protocol_parameters.chain_id;

  // Then add the information about the transaction itself.
  TransactionBundleType transaction_bundle_type =
      TransactionBundleDecoder::GetTransactionBundleType(bundle.encoded_transaction_bundle);

  if (transaction_bundle_type == TransactionBundleType::SINGLE_TRANSACTION) {
    // Include the actual RLP signature components that this transaction was encoded with. These are
    // always the last three RLP elements.
    static thread_local RLPValueView decoded_rlp_transaction;
    RELEASE_ASSERT(bundle.encoded_transaction_bundle.size() > 0);
    bool result;
    if (bundle.encoded_transaction_bundle[0] >= 0xC0) {
      // This is a legacy transaction, so decode directly.
      result = RLPDecoder::Decode(bundle.encoded_transaction_bundle, decoded_rlp_transaction);
    } else {
      // This is a post EIP-2718 transaction. Decode skipping the first byte.
      result = RLPDecoder::Decode(ByteSpanConst(&bundle.encoded_transaction_bundle[1],
                                                bundle.encoded_transaction_bundle.size() - 1),
                                  decoded_rlp_transaction);
    }
    RELEASE_ASSERT(result);
    RELEASE_ASSERT(decoded_rlp_transaction.list.size() >= 3);
    const auto& v_rlp = decoded_rlp_transaction.list[decoded_rlp_transaction.list.size() - 3];
    const auto& r_rlp = decoded_rlp_transaction.list[decoded_rlp_transaction.list.size() - 2];
    const auto& s_rlp = decoded_rlp_transaction.list[decoded_rlp_transaction.list.size() - 1];
    RELEASE_ASSERT(v_rlp.string);
    RELEASE_ASSERT(r_rlp.string);
    RELEASE_ASSERT(s_rlp.string);
    result = result && v_rlp.ReadStaticNumber(eth_transaction.v);
    result = result && r_rlp.ReadStaticNumber(eth_transaction.r);
    result = result && s_rlp.ReadStaticNumber(eth_transaction.s);
    RELEASE_ASSERT(result);

    // Add the Ethereum transaction type to the transaction.
    EthereumTransactionBundleType ethereum_transaction_type =
        TransactionBundleDecoder::GetEthereumTransactionBundleType(
            bundle.encoded_transaction_bundle);
    eth_transaction.type = static_cast<std::uint64_t>(ethereum_transaction_type);

    // Add the custom fields from the ethereum transaction types.
    if (ethereum_transaction_type == EthereumTransactionBundleType::DYNAMIC_FEE) {
      // The transaction should have 12 elements.
      RELEASE_ASSERT(decoded_rlp_transaction.list.size() == 12);

      // Pull out the gas field types.
      result = result &&
          decoded_rlp_transaction.list[3].ReadStaticNumber(eth_transaction.maxFeePerGas.emplace());
      result = result &&
          decoded_rlp_transaction.list[2].ReadStaticNumber(
              eth_transaction.maxPriorityFeePerGas.emplace());
      RELEASE_ASSERT(result);
    }
  }

  if (transaction_bundle_type == TransactionBundleType::TRANSACTION_BATCH) {
    // This transaction was submitted via a transaction batch, leave the signatures as zero.
    eth_transaction.v = 0;
    eth_transaction.r = uint256(0);
    eth_transaction.s = uint256(0);
    eth_transaction.type = 0;
  }

  return eth_transaction;
}

APIEthTransactionReceipt APIEthTransactionReceipt::FromHistoricalTransaction(
    const ChainParameters& chain_parameters, const TransactionId& transaction_id,
    const LedgerBlock& block, const history::HistoricalTransactionBundle& bundle,
    const TransactionView& transaction,
    const history::HistoricalTransactionReceipt& transaction_receipt) {
  // Load the versioned parameters.
  const VersionedProtocolParameters& versioned_parameters =
      chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
          block.consensus_block.block_number);

  // Build the transaction receipt.
  APIEthTransactionReceipt eth_receipt;
  eth_receipt.transactionHash = transaction_id;
  eth_receipt.transactionIndex = transaction_receipt.paid_transaction_index_in_block;
  eth_receipt.blockHash = block.ledger_block_hash;
  eth_receipt.blockNumber = block.consensus_block.block_number;
  eth_receipt.from = transaction.from;
  eth_receipt.to = transaction.to;
  eth_receipt.cumulativeGasUsed = transaction_receipt.cumulative_execution_gas_used_in_block;
  eth_receipt.gasUsed = transaction_receipt.transaction_receipt.execution_gas_consumed;
  eth_receipt.effectiveGasPrice =
      GasPriceOracle::GetGasPrice(block.execution_block.execution_gas_price, versioned_parameters);

  if (transaction_receipt.transaction_receipt.created_contract_address) {
    eth_receipt.contractAddress = *transaction_receipt.transaction_receipt.created_contract_address;
  }
  eth_receipt.status =
      transaction_receipt.transaction_receipt.status == TransactionStatus::SUCCESS ? 1 : 0;

  // Then find the bundle type.
  TransactionBundleType transaction_bundle_type =
      TransactionBundleDecoder::GetTransactionBundleType(bundle.encoded_transaction_bundle);

  if (transaction_bundle_type == TransactionBundleType::SINGLE_TRANSACTION) {
    // This bundle was a single Ethereum transaction. Load the ethereum transaction type.
    EthereumTransactionBundleType ethereum_transaction_bundle_type =
        TransactionBundleDecoder::GetEthereumTransactionBundleType(
            bundle.encoded_transaction_bundle);
    eth_receipt.type = static_cast<std::size_t>(ethereum_transaction_bundle_type);
  }

  // Add the logs, updating the logs bloom filter.
  std::size_t next_log_index = transaction_receipt.first_log_index_in_block;
  for (const auto& log : transaction_receipt.transaction_receipt.logs) {
    APIEthTransactionReceiptLog& eth_log = eth_receipt.logs.emplace_back();
    eth_log.address = log.address;
    eth_log.topics.assign(log.topics.begin(), log.topics.end());
    eth_log.data = json::HexEncodedBytes::FromSpan(log.data.span());
    eth_log.blockNumber = eth_receipt.blockNumber;
    eth_log.transactionHash = eth_receipt.transactionHash;
    eth_log.transactionIndex = eth_receipt.transactionIndex;
    eth_log.blockHash = eth_receipt.blockHash;
    eth_log.logIndex = next_log_index++;

    // Add the transaction log to the bloom filter.
    eth_receipt.logsBloom.AddTransactionLog(log);
  }

  return eth_receipt;
}

APIEthBlockData APIEthBlockData::FromLedgerBlock(const ChainParameters& chain_parameters,
                                                 const history::HistoricalLedgerBlock& block,
                                                 TransactionLoadingMode transaction_loading_mode) {
  // RLP encode the ledger block. This uses Ethereum's standardised block format.
  ByteSpanConst encoded_ledger_block = block.ledger_block.EthereumRLPEncodeBlock(chain_parameters);
  DEBUG_ASSERT(Keccak256::HashData(encoded_ledger_block) == block.ledger_block.ledger_block_hash);

  // Then parse this RLP value.
  RLPValueView rlp_ledger_block;
  bool result = RLPDecoder::Decode(encoded_ledger_block, rlp_ledger_block);
  // This must succeed.
  RELEASE_ASSERT(result);
  RELEASE_ASSERT(rlp_ledger_block.list.size() == 16);

  // And then create the API block data from the RLP block. These decodings must succeed.
  APIEthBlockData block_data;
  block_data.hash = block.ledger_block.ledger_block_hash;
  result = result && rlp_ledger_block.list[0].ReadStaticType(block_data.parentHash);
  result = result && rlp_ledger_block.list[1].ReadStaticType(block_data.sha3Uncles);
  result = result && rlp_ledger_block.list[2].ReadStaticType(block_data.miner);
  result = result && rlp_ledger_block.list[3].ReadStaticType(block_data.stateRoot);
  result = result && rlp_ledger_block.list[4].ReadStaticType(block_data.transactionsRoot);
  result = result && rlp_ledger_block.list[5].ReadStaticType(block_data.receiptsRoot);
  result = result && rlp_ledger_block.list[6].ReadStaticType(block_data.logsBloom);
  result = result && rlp_ledger_block.list[7].ReadStaticNumber(block_data.difficulty);
  result = result && rlp_ledger_block.list[8].ReadStaticNumber(block_data.number);
  result = result && rlp_ledger_block.list[9].ReadStaticNumber(block_data.gasLimit);
  result = result && rlp_ledger_block.list[10].ReadStaticNumber(block_data.gasUsed);
  result = result && rlp_ledger_block.list[11].ReadStaticNumber(block_data.timestamp);
  block_data.extraData = json::HexEncodedBytes::FromSpan(*rlp_ledger_block.list[12].string);
  result = result && rlp_ledger_block.list[13].ReadStaticType(block_data.mixHash);
  result = result && rlp_ledger_block.list[14].ReadStaticType(block_data.nonce);
  result = result && rlp_ledger_block.list[15].ReadStaticNumber(block_data.baseFeePerGas);
  RELEASE_ASSERT(result);

  // Set the "size" field to the encoded RLP size.
  block_data.size = encoded_ledger_block.size();

  if (chain_parameters.local_parameters.api_parameters.generate_eth_compatible_block_bloom_filter) {
    // Reset the block bloom filter, we will reconstruct this for the request.
    block_data.logsBloom = EthereumBloomFilter{};
  }

  // Create the field for the transactions, which we fill in below.
  switch (transaction_loading_mode) {
  case TransactionLoadingMode::kNone: {
    block_data.transactions = std::nullopt;
    break;
  }
  case TransactionLoadingMode::kTransactionIds: {
    block_data.transactions = std::vector<TransactionId>{};
    break;
  }
  case TransactionLoadingMode::kFullTransactions: {
    block_data.transactions = std::vector<APIEthTransaction>{};
    break;
  }
  }

  // Then add the transactions.
  block.ForEachTransaction(
      chain_parameters,
      [&](const history::HistoricalTransactionBundle& bundle, const TransactionId& transaction_id,
          const TransactionView& transaction,
          const history::HistoricalTransactionReceipt& transaction_receipt) {
        switch (transaction_loading_mode) {
        case TransactionLoadingMode::kNone: {
          // We don't need to include any transactions in the block.
          break;
        }
        case TransactionLoadingMode::kTransactionIds: {
          // We have been instructed to include the transaction ID in the block response.
          std::get<std::vector<TransactionId>>(block_data.transactions->value)
              .emplace_back(transaction_id);
          break;
        }
        case TransactionLoadingMode::kFullTransactions: {
          // We have been instructed to include the full transactions in the block response.
          APIEthTransaction eth_transaction = APIEthTransaction::FromHistoricalTransaction(
              chain_parameters, transaction_id, block.ledger_block, bundle, transaction,
              transaction_receipt);
          std::get<std::vector<APIEthTransaction>>(block_data.transactions->value)
              .emplace_back(std::move(eth_transaction));
          break;
        }
        }

        if (chain_parameters.local_parameters.api_parameters
                .generate_eth_compatible_block_bloom_filter) {
          // Add the logs for this transaction to the log bloom filter.
          for (const auto& log : transaction_receipt.transaction_receipt.logs) {
            // Add the transaction log to the bloom filter.
            block_data.logsBloom.AddTransactionLog(log);
          }
        }
      });

  return block_data;
}

APIEthNewHead APIEthNewHead::FromLedgerBlock(const ChainParameters& chain_parameters,
                                             const LedgerBlock& ledger_block) {
  // RLP encode the ledger block. This uses Ethereum's standardised block format.
  ByteSpanConst encoded_ledger_block = ledger_block.EthereumRLPEncodeBlock(chain_parameters);

  // Then parse this RLP value.
  RLPValueView rlp_ledger_block;
  bool result = RLPDecoder::Decode(encoded_ledger_block, rlp_ledger_block);
  // This must succeed.
  RELEASE_ASSERT(result);
  RELEASE_ASSERT(rlp_ledger_block.list.size() == 16);

  // And then create the API block data from the RLP block.
  APIEthNewHead block_data;
  result = result && rlp_ledger_block.list[0].ReadStaticType(block_data.parentHash);
  result = result && rlp_ledger_block.list[1].ReadStaticType(block_data.sha3Uncles);
  result = result && rlp_ledger_block.list[2].ReadStaticType(block_data.miner);
  result = result && rlp_ledger_block.list[3].ReadStaticType(block_data.stateRoot);
  result = result && rlp_ledger_block.list[4].ReadStaticType(block_data.transactionsRoot);
  result = result && rlp_ledger_block.list[5].ReadStaticType(block_data.receiptsRoot);
  result = result && rlp_ledger_block.list[6].ReadStaticType(block_data.logsBloom);
  result = result && rlp_ledger_block.list[7].ReadStaticNumber(block_data.difficulty);
  result = result && rlp_ledger_block.list[8].ReadStaticNumber(block_data.number);
  result = result && rlp_ledger_block.list[9].ReadStaticNumber(block_data.gasLimit);
  result = result && rlp_ledger_block.list[10].ReadStaticNumber(block_data.gasUsed);
  result = result && rlp_ledger_block.list[15].ReadStaticNumber(block_data.baseFeePerGas);
  result = result && rlp_ledger_block.list[11].ReadStaticNumber(block_data.timestamp);
  block_data.extraData = json::HexEncodedBytes::FromSpan(*rlp_ledger_block.list[12].string);
  RELEASE_ASSERT(result);
  return block_data;
}

APIEthFeeHistory
APIEthFeeHistory::FromBlocks(const ChainParameters& chain_parameters,
                             const std::vector<history::HistoricalLedgerBlock>& blocks,
                             const std::vector<double>& reward_percentiles) {
  APIEthFeeHistory fee_history;

  // Set the oldest block.
  fee_history.oldestBlock = blocks[0].ledger_block.consensus_block.block_number;

  // Resize result vectors
  fee_history.baseFeePerGas.resize(blocks.size());
  fee_history.baseFeePerBlobGas.resize(blocks.size());
  fee_history.gasUsedRatio.resize(blocks.size());
  fee_history.blobGasUsedRatio.resize(blocks.size());
  fee_history.reward.resize(blocks.size());

  // Loop over each block included in the response.
  for (std::uint64_t i = 0; i < blocks.size(); i++) {
    // We don't support ethereum blobs, so set these to zero.
    fee_history.baseFeePerBlobGas[i] = uint256(0);
    fee_history.blobGasUsedRatio[i] = 0.0;

    // Get the block.
    const history::HistoricalLedgerBlock& ledger_block = blocks[i];

    std::uint64_t gas_used = ledger_block.ledger_block.execution_block.execution_gas_used;
    std::uint64_t gas_limit = ledger_block.ledger_block.execution_block.execution_gas_limit;

    // Default to 0.0 if gas limit is zero.
    double gas_used_ratio = 0.0;
    if (gas_limit != 0) {
      gas_used_ratio = static_cast<double>(gas_used) / static_cast<double>(gas_limit);
    }

    // Load the versioned parameters.
    const VersionedProtocolParameters& versioned_parameters =
        chain_parameters.protocol_parameters.GetVersionedParametersForBlock(
            ledger_block.ledger_block.consensus_block.block_number);

    // Set the gas fees.
    fee_history.baseFeePerGas[i] = GasPriceOracle::GetGasPrice(
        ledger_block.ledger_block.execution_block.execution_gas_price, versioned_parameters);
    fee_history.gasUsedRatio[i] = gas_used_ratio;

    // We don't currently have a priority fee, which means the priority fee at every percentile is
    // zero.
    fee_history.reward[i].resize(reward_percentiles.size());
    std::fill(fee_history.reward[i].begin(), fee_history.reward[i].end(), uint256(0));
  }

  return fee_history;
}

}  // namespace somnia::api