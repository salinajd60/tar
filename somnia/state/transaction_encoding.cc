#include "somnia/state/transaction_encoding.h"
#include "somnia/parameters/protocol_parameters.h"
#include "somnia/state/transaction_batch.h"

namespace somnia {

// Ethereum transactions always start with either a byte >= 0xC0, which are legacy transactions,
// or a byte which is equal to one of the `EthereumTransactionBundleType`s.
//
// We can therefore use a special marker byte, 0xBF, which is none of these, to signify a
// transaction batch.
static constexpr std::uint8_t kTransactionBatchMarkerByte = 0xBF;

// Single transactions sent to this address are interpreted as account BLS links.
static constexpr Address kAccountBLSLinkToAccount = AddressFromInt(300);

// We store this information at the beginning of a serialised transaction batch, in order to quickly
// get header information about the batch.
struct TransactionBatchHeader {
  std::uint64_t num_transactions;
  std::uint64_t validation_gas;
  Hash merkle_root;

  static TransactionBatchHeader
  FromTransactionBatch(const TransactionBatchView& transaction_batch) {
    TransactionBatchHeader header;
    header.num_transactions = transaction_batch.num_transactions;
    header.validation_gas = transaction_batch.validation_gas;
    header.merkle_root = transaction_batch.merkle_root;
    return header;
  }

  auto CollectProperties() const {
    return smash::Properties(num_transactions, smash::Tombstone<std::uint64_t>(),
                             smash::Tombstone<smash::TombstonedStruct>(), validation_gas,
                             merkle_root);
  }

  bool operator==(const TransactionBatchHeader&) const = default;
};

TransactionBundleType
TransactionBundleDecoder::GetTransactionBundleType(ByteSpanConst encoded_transaction_bundle) {
  if (encoded_transaction_bundle.size() > 0 &&
      encoded_transaction_bundle[0] == kTransactionBatchMarkerByte) {
    return TransactionBundleType::TRANSACTION_BATCH;
  } else {
    return TransactionBundleType::SINGLE_TRANSACTION;
  }
}

std::uint64_t
TransactionBundleDecoder::GetNumTransactions(ByteSpanConst encoded_transaction_bundle) {
  // First get the transaction bundle type.
  TransactionBundleType transaction_bundle_type =
      GetTransactionBundleType(encoded_transaction_bundle);

  if (transaction_bundle_type == TransactionBundleType::SINGLE_TRANSACTION) {
    // Single transaction bundles always have one transaction.
    return 1;
  }

  if (transaction_bundle_type == TransactionBundleType::TRANSACTION_BATCH) {
    // Transaction batches contain a marker byte, followed by the smash encoded
    // TransactionBatchHeader. Use this header to find the number of transactions in the batch.
    smash::SmashDecoder decoder{encoded_transaction_bundle};

    // First skip the marker byte.
    if (!decoder.TrySkip<std::uint8_t>()) {
      // This is an invalid transaction batch.
      return 0;
    }

    // Then try and decode the batch header.
    TransactionBatchHeader batch_header;
    if (!decoder.TryRead(batch_header)) {
      // This is an invalid transaction batch.
      return 0;
    }

    return batch_header.num_transactions;
  }

  RELEASE_ASSERT(false);
  return 0;
}

std::uint64_t
TransactionBundleDecoder::GetValidationGas(const ChainParameters& chain_parameters,
                                           const VersionedProtocolParameters& versioned_parameters,
                                           ByteSpanConst encoded_transaction_bundle) {
  // First get the transaction type.
  TransactionBundleType transaction_bundle_type =
      GetTransactionBundleType(encoded_transaction_bundle);

  if (transaction_bundle_type == TransactionBundleType::SINGLE_TRANSACTION) {
    // Single transactions need to be decoded in order to get their validation gas. No need to
    // verify the signature though, so we just pass a zero address as the trusted signer.
    TransactionView transaction;
    if (!DecodeAndValidateSingleTransaction(chain_parameters, versioned_parameters,
                                            encoded_transaction_bundle, ZeroAddress(),
                                            transaction)) {
      // This is an invalid transaction.
      return 0;
    }

    // This is a valid transaction. Return the validation gas when this is ECDSA signed (which is
    // the case for a single transaction).
    return transaction.GetValidationGasFeeIfECDSASigned(chain_parameters);
  }

  if (transaction_bundle_type == TransactionBundleType::TRANSACTION_BATCH) {
    // Transaction batches contain a marker byte, followed by the smash encoded
    // TransactionBatchHeader. Use this header to find the total validation gas in the batch.
    smash::SmashDecoder decoder{encoded_transaction_bundle};

    // First skip the marker byte.
    if (!decoder.TrySkip<std::uint8_t>()) {
      // This is an invalid transaction batch.
      return {};
    }

    // Then try and decode the batch header.
    TransactionBatchHeader batch_header;
    if (!decoder.TryRead(batch_header)) {
      // This is an invalid transaction batch.
      return {};
    }

    return batch_header.validation_gas;
  }

  RELEASE_ASSERT(false);
  return {};
}

EthereumTransactionBundleType TransactionBundleDecoder::GetEthereumTransactionBundleType(
    ByteSpanConst encoded_transaction_bundle) {
  RELEASE_ASSERT(GetTransactionBundleType(encoded_transaction_bundle) ==
                 TransactionBundleType::SINGLE_TRANSACTION);
  RELEASE_ASSERT(!encoded_transaction_bundle.empty());

  // Look at the first byte of the encoded transaction to determine the transaction type.
  if (encoded_transaction_bundle[0] >= 0xC0) {
    return EthereumTransactionBundleType::LEGACY;
  } else {
    // This is a post EIP-2718 transaction. Pull out the transaction type.
    return static_cast<EthereumTransactionBundleType>(encoded_transaction_bundle[0]);
  }
}

TransactionId
TransactionBundleDecoder::GetSingleTransactionId(ByteSpanConst encoded_transaction_bundle) {
  // For single transactions, the single transaction ID is the Keccak256 hash of the encoded
  // transaction, the same as Ethereum's transaction hash.
  RELEASE_ASSERT(GetTransactionBundleType(encoded_transaction_bundle) ==
                 TransactionBundleType::SINGLE_TRANSACTION);
  return Keccak256::HashData(encoded_transaction_bundle);
}

Optional<TransactionId>
TransactionBundleDecoder::GetTransactionBatchTransactionId(const ChainParameters& chain_parameters,
                                                           ByteSpanConst encoded_transaction_bundle,
                                                           std::uint64_t transaction_index) {
  // For transaction batches, the transaction IDs for each transaction is the first 30 bytes of the
  // merkle root hash of the transaction batch, followed by two bytes of the transaction index
  // in the batch.
  RELEASE_ASSERT(GetTransactionBundleType(encoded_transaction_bundle) ==
                 TransactionBundleType::TRANSACTION_BATCH);

  // Pull out the `TransactionBatchHeader` of the batch.
  smash::SmashDecoder decoder{encoded_transaction_bundle};

  // First skip the marker byte.
  if (!decoder.TrySkip<std::uint8_t>()) {
    // This is an invalid transaction batch.
    return std::nullopt;
  }

  // Then try and decode the batch header.
  TransactionBatchHeader batch_header;
  if (!decoder.TryRead(batch_header)) {
    // This is an invalid transaction batch.
    return std::nullopt;
  }

  if (transaction_index >= batch_header.num_transactions) {
    // This index is out of range.
    return std::nullopt;
  }

  if (batch_header.num_transactions >
      chain_parameters.protocol_parameters.max_num_transactions_per_transaction_bundle) {
    // This batch has too many transactions.
    return std::nullopt;
  }
  RELEASE_ASSERT(chain_parameters.protocol_parameters.max_num_transactions_per_transaction_bundle <=
                 ((1ull << 16) - 1));

  // And calculate the transaction ID.
  return CalculateTransactionBatchTransactionIdFromMerkleRoot(batch_header.merkle_root,
                                                              transaction_index);
}

std::uint64_t
TransactionBundleDecoder::GetIndexOfTransactionInBatch(const TransactionId& transaction_id) {
  // The index in the batch is stored in the lower two bytes of the transaction ID, in little endian
  // format.
  std::uint64_t index_in_batch = 0;
  memcpy(&index_in_batch, &transaction_id[transaction_id.size() - 2], 2);
  return index_in_batch;
}

TransactionBundleId TransactionBundleDecoder::GetTransactionBundleIdFromTransactionId(
    const TransactionId& transaction_id) {
  // Load the first 30 bytes of the transaction ID. For single transactions, this is the first 30
  // bytes of the Keccak256 transaction hash, for transaction batches this is the first 30 bytes of
  // the merkle root of the hash.
  Hash result = transaction_id;
  static_assert(sizeof(result) == 32);
  result[30] = 0;
  result[31] = 0;
  return result;
}

bool TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
    const ChainParameters& chain_parameters,
    const VersionedProtocolParameters& versioned_parameters,
    ByteSpanConst encoded_transaction_bundle, Optional<Address> skip_validation_using_sender,
    TransactionView& transaction) {
  RELEASE_ASSERT(GetTransactionBundleType(encoded_transaction_bundle) ==
                 TransactionBundleType::SINGLE_TRANSACTION);
  if (encoded_transaction_bundle.empty()) {
    // This is not a valid transaction.
    return false;
  }

  if (encoded_transaction_bundle.size() >
      chain_parameters.protocol_parameters.maximum_uncompressed_bytes_per_transaction) {
    // This encoded transaction is too large.
    return false;
  }

  // Split the transaction into the signature and the transaction without the signature.
  static thread_local RLPValueView rlp_transaction;
  static thread_local std::vector<std::uint8_t> signable_transaction_data;
  EthereumTransactionBundleType transaction_bundle_type;
  ecdsa::Signature ecdsa_signature;
  if (!SplitEthereumTransaction(chain_parameters, encoded_transaction_bundle,
                                transaction_bundle_type, rlp_transaction, signable_transaction_data,
                                ecdsa_signature)) {
    return false;
  }

  Address transaction_sender;
  if (skip_validation_using_sender) {
    // We have been told who the sender is, and been asked to trust this is signed, to avoid
    // re-validating the signature.
    transaction_sender = *skip_validation_using_sender;
  } else {
    // We don't know who the sender is, so hash the transaction without its signature, which is
    // the hash that was ECDSA signed.
    Hash signed_transaction_hash = Keccak256::HashData(signable_transaction_data);

    // And recover the sender using this hash and the signature.
    Optional<Address> recovered_sender =
        ecdsa::RecoverAddressFromSignature(signed_transaction_hash, ecdsa_signature);
    if (!recovered_sender) {
      // This was not a valid signature.
      return false;
    }
    transaction_sender = *recovered_sender;
  }

  // And then unpack the transaction from the encoded transaction.
  if (!UnpackEthereumTransaction(chain_parameters, encoded_transaction_bundle, rlp_transaction,
                                 transaction_sender, transaction)) {
    // Unpacking the transaction failed.
    return false;
  }

  // Verify the transaction itself is valid.
  if (!transaction.TransactionIsValid(chain_parameters, versioned_parameters)) {
    return false;
  }

  if (transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK &&
      !skip_validation_using_sender) {
    // This transaction is an account BLS link. Validate the account link.
    if (!ValidateAccountBLSLinkTransaction(chain_parameters, transaction)) {
      return false;
    }
  }

  return true;
}

bool TransactionBundleDecoder::SplitEthereumTransaction(
    const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
    EthereumTransactionBundleType& transaction_bundle_type, RLPValueView& rlp_transaction,
    std::vector<std::uint8_t>& signable_transaction_data, ecdsa::Signature& ecdsa_signature) {
  transaction_bundle_type = GetEthereumTransactionBundleType(encoded_transaction_bundle);
  switch (transaction_bundle_type) {
  case EthereumTransactionBundleType::LEGACY: {
    return SplitLegacyEthereumTransaction(chain_parameters, encoded_transaction_bundle,
                                          rlp_transaction, signable_transaction_data,
                                          ecdsa_signature);
  }
  case EthereumTransactionBundleType::ACCESS_LIST: {
    return SplitEIP2930EthereumTransaction(chain_parameters, encoded_transaction_bundle,
                                           rlp_transaction, signable_transaction_data,
                                           ecdsa_signature);
  }
  case EthereumTransactionBundleType::DYNAMIC_FEE: {
    return SplitEIP1559EthereumTransaction(chain_parameters, encoded_transaction_bundle,
                                           rlp_transaction, signable_transaction_data,
                                           ecdsa_signature);
  }
  default: {
    spdlog::debug("Received unsupported Ethereum transaction type: {}",
                  static_cast<int>(GetEthereumTransactionBundleType(encoded_transaction_bundle)));
    return false;
  }
  }
}

bool TransactionBundleDecoder::UnpackEthereumTransaction(const ChainParameters& chain_parameters,
                                                         ByteSpanConst encoded_transaction_bundle,
                                                         const RLPValueView& rlp_transaction,
                                                         const Address& transaction_sender,
                                                         TransactionView& transaction) {
  switch (GetEthereumTransactionBundleType(encoded_transaction_bundle)) {
  case EthereumTransactionBundleType::LEGACY: {
    return UnpackLegacyEthereumTransaction(chain_parameters, rlp_transaction, transaction_sender,
                                           transaction);
  }
  case EthereumTransactionBundleType::ACCESS_LIST: {
    return UnpackEIP2930EthereumTransaction(chain_parameters, rlp_transaction, transaction_sender,
                                            transaction);
  }
  case EthereumTransactionBundleType::DYNAMIC_FEE: {
    return UnpackEIP1559EthereumTransaction(chain_parameters, rlp_transaction, transaction_sender,
                                            transaction);
  }
  default: {
    spdlog::debug("Received unsupported Ethereum transaction type: {}",
                  static_cast<int>(GetEthereumTransactionBundleType(encoded_transaction_bundle)));
    return false;
  }
  }
}

bool TransactionBundleDecoder::SplitLegacyEthereumTransaction(
    const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
    RLPValueView& rlp_transaction, std::vector<std::uint8_t>& signable_transaction_data,
    ecdsa::Signature& ecdsa_signature) {
  // Decode the RLP data.
  if (!RLPDecoder::Decode(encoded_transaction_bundle, rlp_transaction)) {
    return false;
  }

  // We should have 9 elements.
  if (rlp_transaction.list.size() != 9) {
    return false;
  }

  // Unpack the last three elements which make up the signatures.
  uint256 v;
  uint256 r, s;
  if (!rlp_transaction.list[6].ReadStaticNumber<uint256>(v) ||
      !rlp_transaction.list[7].ReadStaticNumber<uint256>(r) ||
      !rlp_transaction.list[8].ReadStaticNumber<uint256>(s)) {
    return false;
  }

  // Validate the signature values.
  if (!ValidateSignatureValues(r, s)) {
    return false;
  }

  if (UNLIKELY(v <= 28)) {
    // This is a pre EIP-155 transaction. See if this type of transaction is allowed.
    if (!chain_parameters.protocol_parameters.allow_pre_eip_155_transactions) {
      spdlog::debug("Received pre-155 transaction");
      return false;
    }

    // We are allowing pre EIP-155 transactions. Calculate the signature parity. The `v` must
    // either be 27 or 28.
    if (v < 27) {
      return false;
    }
    bool v_parity = v == 28;

    // Then use these parts to load the signature.
    ecdsa_signature = ecdsa::BuildSignatureFromParts(v_parity, r, s);

    // And remove the signature components to the format that pre EIP-155 transactions expect.
    rlp_transaction.list.resize(6);

    // And then encode the RLP transaction, which is now the unsigned format.
    RLPEncoder::Encode(rlp_transaction, signable_transaction_data);
    return true;
  }

  // This is a post EIP-155 transaction. Calculate the signature parity and chain ID from the `v`
  // component (described in EIP-155).
  uint256 chain_id = uint256::SubAllowingUnderflow(v, 35) / 2;
  bool v_parity = (v % 2) == 0;
  if (chain_id != chain_parameters.protocol_parameters.chain_id) {
    // This signature was for a different chain ID.
    spdlog::debug("Received transaction for incorrect chain ID: {}", chain_id);
    return false;
  }

  // Then use these parts to load the signature.
  ecdsa_signature = ecdsa::BuildSignatureFromParts(v_parity, r, s);

  // Then set the signature components to the format that legacy transactions expect.
  static thread_local std::vector<std::uint8_t> chain_id_storage;
  rlp_transaction.list[6] = RLPValueView::FromStaticNumber(
      chain_parameters.protocol_parameters.chain_id, chain_id_storage);
  static thread_local std::vector<std::uint8_t> zero_storage;
  auto zero_value = RLPValueView::FromStaticNumber(0, zero_storage);
  rlp_transaction.list[7] = zero_value;
  rlp_transaction.list[8] = zero_value;

  // And then encode the RLP transaction, which is now the unsigned format.
  RLPEncoder::Encode(rlp_transaction, signable_transaction_data);
  return true;
}

bool TransactionBundleDecoder::UnpackLegacyEthereumTransaction(
    const ChainParameters& chain_parameters, const RLPValueView& rlp_transaction,
    const Address& transaction_sender, TransactionView& transaction) {
  // Set the sender directly.
  transaction.from = transaction_sender;

  // We should have 9 or 6 elements, depending on if it is a pre EIP-155 transaction.
  if (rlp_transaction.list.size() != 9 &&
      (!chain_parameters.protocol_parameters.allow_pre_eip_155_transactions ||
       rlp_transaction.list.size() != 6)) {
    return false;
  }

  // Unpack the transaction data.
  if (!rlp_transaction.list[0].ReadStaticNumber<std::uint64_t>(transaction.nonce) ||
      !rlp_transaction.list[2].ReadStaticNumber<std::uint64_t>(transaction.execution_gas_limit) ||
      !rlp_transaction.list[4].ReadStaticNumber<uint256>(transaction.value)) {
    return false;
  }
  if (!rlp_transaction.list[5].string) {
    return false;
  }
  transaction.data = *rlp_transaction.list[5].string;

  // Load the transaction target, which may be the nil string.
  if (rlp_transaction.list[3].IsNilString()) {
    transaction.transaction_type = TransactionType::CREATE_CONTRACT;
    transaction.to = ZeroAddress();
  } else {
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    if (!rlp_transaction.list[3].ReadStaticType<Address>(transaction.to)) {
      return false;
    }
    if (transaction.to == kAccountBLSLinkToAccount) {
      transaction.transaction_type = TransactionType::ACCOUNT_BLS_LINK;
    }
  }

  // Unpack the gas price.
  if (!rlp_transaction.list[1].ReadStaticNumber(transaction.gas_price_limit)) {
    return false;
  }

  return true;
}

bool TransactionBundleDecoder::SplitEIP2930EthereumTransaction(
    const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
    RLPValueView& rlp_transaction, std::vector<std::uint8_t>& signable_transaction_data,
    ecdsa::Signature& ecdsa_signature) {
  // Decode the RLP data.
  RELEASE_ASSERT(encoded_transaction_bundle.size() > 0);
  ByteSpanConst rlp_encoded_data =
      ByteSpanConst(encoded_transaction_bundle.data() + 1, encoded_transaction_bundle.size() - 1);
  if (!RLPDecoder::Decode(rlp_encoded_data, rlp_transaction)) {
    return false;
  }

  // We should have 11 elements.
  if (rlp_transaction.list.size() != 11) {
    return false;
  }

  // Unpack the chain ID.
  uint256 chain_id;
  if (!rlp_transaction.list[0].ReadStaticNumber(chain_id)) {
    return false;
  }

  if (chain_id != chain_parameters.protocol_parameters.chain_id) {
    // This transaction is for the wrong chain.
    spdlog::debug("Received transaction for incorrect chain ID: {}", chain_id);
    return false;
  }

  // Unpack the last three elements which make up the signatures.
  std::uint8_t v;
  uint256 r, s;
  if (!rlp_transaction.list[8].ReadStaticNumber<std::uint8_t>(v) ||
      !rlp_transaction.list[9].ReadStaticNumber<uint256>(r) ||
      !rlp_transaction.list[10].ReadStaticNumber<uint256>(s)) {
    return false;
  }
  ecdsa_signature = ecdsa::BuildSignatureFromParts(v, r, s);

  // Validate the signature values.
  if (!ValidateSignatureValues(r, s)) {
    return false;
  }

  // Then remove these from the RLP data.
  rlp_transaction.list.resize(8);

  // Then prepare the signable transaction data with the transaction type.
  signable_transaction_data.clear();
  signable_transaction_data.emplace_back(
      static_cast<std::uint8_t>(EthereumTransactionBundleType::ACCESS_LIST));

  // Then encode the RLP data into the signable data.
  RLPEncoder::EncodeIntoOutput(rlp_transaction, signable_transaction_data);
  return true;
}

bool TransactionBundleDecoder::UnpackEIP2930EthereumTransaction(
    const ChainParameters& chain_parameters, const RLPValueView& rlp_transaction,
    const Address& transaction_sender, TransactionView& transaction) {
  // Set the sender directly.
  transaction.from = transaction_sender;

  // We should have 8 elements.
  if (rlp_transaction.list.size() != 8) {
    return false;
  }

  // Unpack the transaction data.
  if (!rlp_transaction.list[1].ReadStaticNumber<std::uint64_t>(transaction.nonce) ||
      !rlp_transaction.list[3].ReadStaticNumber<std::uint64_t>(transaction.execution_gas_limit) ||
      !rlp_transaction.list[5].ReadStaticNumber<uint256>(transaction.value)) {
    return false;
  }
  if (!rlp_transaction.list[6].string) {
    return false;
  }
  transaction.data = *rlp_transaction.list[6].string;

  // Load the transaction target, which may be the nil string.
  if (rlp_transaction.list[4].IsNilString()) {
    transaction.transaction_type = TransactionType::CREATE_CONTRACT;
    transaction.to = ZeroAddress();
  } else {
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    if (!rlp_transaction.list[4].ReadStaticType<Address>(transaction.to)) {
      return false;
    }
    if (transaction.to == kAccountBLSLinkToAccount) {
      transaction.transaction_type = TransactionType::ACCOUNT_BLS_LINK;
    }
  }

  // Unpack the gas price.
  if (!rlp_transaction.list[2].ReadStaticNumber(transaction.gas_price_limit)) {
    return false;
  }

  return true;
}

bool TransactionBundleDecoder::SplitEIP1559EthereumTransaction(
    const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
    RLPValueView& rlp_transaction, std::vector<std::uint8_t>& signable_transaction_data,
    ecdsa::Signature& ecdsa_signature) {
  // Decode the RLP data.
  RELEASE_ASSERT(encoded_transaction_bundle.size() > 0);
  ByteSpanConst rlp_encoded_data =
      ByteSpanConst(encoded_transaction_bundle.data() + 1, encoded_transaction_bundle.size() - 1);
  if (!RLPDecoder::Decode(rlp_encoded_data, rlp_transaction)) {
    return false;
  }

  // We should have 12 elements.
  if (rlp_transaction.list.size() != 12) {
    return false;
  }

  // Unpack the chain ID.
  uint256 chain_id;
  if (!rlp_transaction.list[0].ReadStaticNumber(chain_id)) {
    return false;
  }

  if (chain_id != chain_parameters.protocol_parameters.chain_id) {
    // This transaction is for the wrong chain.
    spdlog::debug("Received transaction for incorrect chain ID: {}", chain_id);
    return false;
  }

  // Unpack the last three elements which make up the signatures.
  std::uint8_t v;
  uint256 r, s;
  if (!rlp_transaction.list[9].ReadStaticNumber<std::uint8_t>(v) ||
      !rlp_transaction.list[10].ReadStaticNumber<uint256>(r) ||
      !rlp_transaction.list[11].ReadStaticNumber<uint256>(s)) {
    return false;
  }
  ecdsa_signature = ecdsa::BuildSignatureFromParts(v, r, s);

  // Validate the signature values.
  if (!ValidateSignatureValues(r, s)) {
    return false;
  }

  // Then remove these from the RLP data.
  rlp_transaction.list.resize(9);

  // Then prepare the signable transaction data with the transaction type.
  signable_transaction_data.clear();
  signable_transaction_data.emplace_back(
      static_cast<std::uint8_t>(EthereumTransactionBundleType::DYNAMIC_FEE));

  // Then encode the RLP data into the signable data.
  RLPEncoder::EncodeIntoOutput(rlp_transaction, signable_transaction_data);
  return true;
}

bool TransactionBundleDecoder::UnpackEIP1559EthereumTransaction(
    const ChainParameters& chain_parameters, const RLPValueView& rlp_transaction,
    const Address& transaction_sender, TransactionView& transaction) {
  // Set the sender directly.
  transaction.from = transaction_sender;

  // We should have 9 elements.
  if (rlp_transaction.list.size() != 9) {
    return false;
  }

  // Unpack the transaction data.
  if (!rlp_transaction.list[1].ReadStaticNumber<std::uint64_t>(transaction.nonce) ||
      !rlp_transaction.list[4].ReadStaticNumber<std::uint64_t>(transaction.execution_gas_limit) ||
      !rlp_transaction.list[6].ReadStaticNumber<uint256>(transaction.value)) {
    return false;
  }
  if (!rlp_transaction.list[7].string) {
    return false;
  }
  transaction.data = *rlp_transaction.list[7].string;

  // Load the transaction target, which may be the nil string.
  if (rlp_transaction.list[5].IsNilString()) {
    transaction.transaction_type = TransactionType::CREATE_CONTRACT;
    transaction.to = ZeroAddress();
  } else {
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    if (!rlp_transaction.list[5].ReadStaticType<Address>(transaction.to)) {
      return false;
    }
    if (transaction.to == kAccountBLSLinkToAccount) {
      transaction.transaction_type = TransactionType::ACCOUNT_BLS_LINK;
    }
  }

  // Unpack the gas price (this is the maxFeePerGas field).
  if (!rlp_transaction.list[3].ReadStaticNumber(transaction.gas_price_limit)) {
    return false;
  }

  return true;
}

bool TransactionBundleDecoder::ValidateAccountBLSLinkTransaction(
    const ChainParameters& chain_parameters, const TransactionView& transaction) {
  RELEASE_ASSERT(transaction.transaction_type == TransactionType::ACCOUNT_BLS_LINK);

  if (!chain_parameters.protocol_parameters.allow_transaction_batches) {
    // Transaction batches are not supported on this chain, so we do not allow account links either.
    return false;
  }

  // This transaction is an account BLS link. Decode the account link from the transaction data.
  AccountBLSLink account_bls_link;
  if (!smash::DeserialiseFromBuffer(transaction.data, account_bls_link)) {
    // This transaction does not contain a valid account BLS link.
    return false;
  }

  // And verify the account link.
  if (!account_bls_link.Verify(transaction.from)) {
    // This account link is invalid.
    return false;
  }

  return true;
}

bool TransactionBundleDecoder::ValidateSignatureValues(uint256 r, uint256 s) {
  // This matches geth's ValidateSignatureValues.
  if (r < 1 || s < 1) {
    return false;
  }

  // We include the EIP-2 rules around signature malleability.
  static const uint256 secp256k1N =
      uint256::FromHexString("0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141");
  static const uint256 secp256k1halfN = secp256k1N / 2;
  if (s > secp256k1halfN) {
    return false;
  }

  return r < secp256k1N && s < secp256k1N;
}

bool TransactionBundleDecoder::DecodeAndValidateTransactionBatch(
    const ChainParameters& chain_parameters, LedgerBlockNumber current_block_number,
    const SharedWorldState& world_state, ByteSpanConst encoded_transaction_bundle,
    Span<TransactionView> transactions) {
  RELEASE_ASSERT(GetTransactionBundleType(encoded_transaction_bundle) ==
                 TransactionBundleType::TRANSACTION_BATCH);

  // Transaction batches are encoded as a marker byte, followed by an encoded
  // TransactionBatchHeader, followed by the smash encoded TransactionBatch itself.
  smash::SmashDecoder decoder{encoded_transaction_bundle};

  // First skip the marker byte.
  if (!decoder.TrySkip<std::uint8_t>()) {
    // This is an invalid transaction batch.
    return false;
  }

  // Then parse the batch header.
  TransactionBatchHeader batch_header;
  if (!decoder.TryRead(batch_header)) {
    // This is an invalid transaction batch.
    return false;
  }

  // Then decode the transaction batch. This view will hold memory backed by
  // `encoded_transaction_bundle`.
  TransactionBatchView transaction_batch;
  if (!decoder.TryRead(transaction_batch)) {
    // This is an invalid transaction batch.
    return false;
  }

  // The batch must match the header.
  if (batch_header != TransactionBatchHeader::FromTransactionBatch(transaction_batch)) {
    return false;
  }

  // Now we have the transaction batch, decode and validate it.
  if (!transaction_batch.DecodeAndValidateBatch(chain_parameters, current_block_number, world_state,
                                                transactions)) {
    // The batch is invalid.
    return false;
  }

  return true;
}

bool TransactionBundleDecoder::DecodeWithoutValidatingTransactionBatch(
    ByteSpanConst encoded_transaction_bundle, Span<TransactionView> transactions) {
  RELEASE_ASSERT(GetTransactionBundleType(encoded_transaction_bundle) ==
                 TransactionBundleType::TRANSACTION_BATCH);

  // Transaction batches are encoded as a marker byte, followed by an encoded
  // TransactionBatchHeader, followed by the smash encoded TransactionBatch itself.
  smash::SmashDecoder decoder{encoded_transaction_bundle};

  // First skip the marker byte.
  if (!decoder.TrySkip<std::uint8_t>()) {
    // This is an invalid transaction batch.
    return false;
  }

  // Then parse the batch header.
  TransactionBatchHeader batch_header;
  if (!decoder.TryRead(batch_header)) {
    // This is an invalid transaction batch.
    return false;
  }

  // Then decode the transaction batch. This view will hold memory backed by
  // `encoded_transaction_bundle`.
  TransactionBatchView transaction_batch;
  if (!decoder.TryRead(transaction_batch)) {
    // This is an invalid transaction batch.
    return false;
  }

  // Then pull out the transaction from the encoded transactions.
  smash::SmashDecoder transaction_decoder{transaction_batch.encoded_transactions};
  RELEASE_ASSERT(transaction_batch.num_transactions == transactions.size());
  for (std::size_t transaction_index = 0; transaction_index < transaction_batch.num_transactions;
       transaction_index++) {
    // Decode the transaction.
    TransactionView& transaction = transactions[transaction_index];
    if (!transaction_decoder.TryRead(transaction)) {
      // Decoding this transaction failed. Stop.
      return false;
    }
  }

  return true;
}

void TransactionBundleEncoder::EncodeAndSignSingleTransaction(
    const ChainParameters& chain_parameters, const TransactionView& transaction,
    const ecdsa::PrivateKey& private_key, std::vector<std::uint8_t>& output) {
  // We encode single transactions as legacy Ethereum transactions.
  static thread_local RLPValueView rlp_transaction;
  static thread_local std::vector<std::vector<std::uint8_t>> storage;
  rlp_transaction.list.resize(9);
  storage.resize(9);
  rlp_transaction.list[0] = RLPValueView::FromStaticNumber(transaction.nonce, storage[0]);
  rlp_transaction.list[1] = RLPValueView::FromStaticNumber(transaction.gas_price_limit, storage[1]);
  rlp_transaction.list[2] =
      RLPValueView::FromStaticNumber(transaction.execution_gas_limit, storage[2]);
  rlp_transaction.list[3] = RLPValueView::FromStaticType(transaction.to, storage[3]);
  rlp_transaction.list[4] = RLPValueView::FromStaticNumber(transaction.value, storage[4]);
  rlp_transaction.list[5] = RLPValueView::FromString(transaction.data);
  // Fill the signature components with the format that we sign.
  rlp_transaction.list[6] =
      RLPValueView::FromStaticNumber(chain_parameters.protocol_parameters.chain_id, storage[6]);
  rlp_transaction.list[7] = RLPValueView::FromStaticNumber(0, storage[7]);
  rlp_transaction.list[8] = RLPValueView::FromStaticNumber(0, storage[8]);

  // Then encode the transaction, without the signature.
  static thread_local std::vector<std::uint8_t> encoded_transaction_bundle;
  RLPEncoder::Encode(rlp_transaction, encoded_transaction_bundle);

  // Then hash this format.
  Hash signed_hash = Keccak256::HashData(encoded_transaction_bundle);

  // And sign this hash.
  ecdsa::Signature signature = ecdsa::CreateSignature(signed_hash, private_key);

  // And break up this signature.
  bool v;
  uint256 r;
  uint256 s;
  ecdsa::BreakSignatureIntoParts(signature, v, r, s);

  // And then set these components into the rlp transaction.
  rlp_transaction.list[6] = RLPValueView::FromStaticNumber(
      chain_parameters.protocol_parameters.chain_id * 2 + 35 + (v ? 1 : 0), storage[6]);
  rlp_transaction.list[7] = RLPValueView::FromStaticNumber(r, storage[7]);
  rlp_transaction.list[8] = RLPValueView::FromStaticNumber(s, storage[8]);

  // And encode the transaction, including the signature, into the output.
  RLPEncoder::Encode(rlp_transaction, output);
}

void TransactionBundleEncoder::EncodeTransactionBatch(const TransactionBatchView& transaction_batch,
                                                      std::vector<std::uint8_t>& output) {
  // For transaction batches, we encode a marker byte, then a smash encoded
  // TransactionBatchHeader, then the TransactionBatch.
  static thread_local smash::SmashEncoder encoder;
  encoder.Reset();

  // Encode the marker byte.
  encoder.Write<std::uint8_t>(kTransactionBatchMarkerByte);

  // Encode the header.
  TransactionBatchHeader header = TransactionBatchHeader::FromTransactionBatch(transaction_batch);
  encoder.Write(header);

  // Encode the batch itself.
  encoder.Write(transaction_batch);

  // Move the result into the output.
  encoder.MoveIntoVector(output);
}

void TransactionBundleEncoder::EncodeAndSignAccountBLSLinkTransaction(
    const ChainParameters& chain_parameters, const crypto::PrivateKeys& sender_private_keys,
    const AccountBLSLink& account_bls_link, std::uint64_t account_nonce,
    std::vector<std::uint8_t>& output) {
  // We sent account BLS links as normal Ethereum transactions, to a dedicated account, with the
  // account link smash encoded into the data.
  //
  // These transactions are idempotent (an account can only be linked once), so we allow any
  // nonce.
  TransactionView transaction;
  transaction.transaction_type = TransactionType::ACCOUNT_BLS_LINK;
  transaction.from = sender_private_keys.GetAddress();
  transaction.nonce = account_nonce;
  transaction.execution_gas_limit = chain_parameters.protocol_parameters.account_link_execution_gas;
  transaction.to = kAccountBLSLinkToAccount;
  transaction.value = 0;
  transaction.data = smash::SerialiseToBuffer(account_bls_link);
  return EncodeAndSignSingleTransaction(chain_parameters, transaction,
                                        sender_private_keys.GetECDSAPrivateKey(), output);
}

}  // namespace somnia
