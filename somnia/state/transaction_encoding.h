#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/crypto/ecdsa.h"
#include "somnia/lib/rlp.h"
#include "somnia/parameters/parameters.h"
#include "somnia/state/transaction.h"

namespace somnia {

enum class TransactionBundleType { SINGLE_TRANSACTION, TRANSACTION_BATCH };
using SignedSingleTransaction = ByteSpanConst;
using UnsignedSingleTransaction = ByteSpanConst;

// https://github.com/ethereum/go-ethereum/blob/master/core/types/transaction.go#L46
enum class EthereumTransactionBundleType { LEGACY = 0, ACCESS_LIST = 1, DYNAMIC_FEE = 2, BLOB = 3 };

struct TransactionBundleDecoder {
  static TransactionBundleType GetTransactionBundleType(ByteSpanConst encoded_transaction_bundle);
  static std::uint64_t GetNumTransactions(ByteSpanConst encoded_transaction_bundle);
  // This returns the validation gas used to validate this transaction.
  static std::uint64_t GetValidationGas(const ChainParameters& chain_parameters,
                                        const VersionedProtocolParameters& versioned_parameters,
                                        ByteSpanConst encoded_transaction_bundle);
  // This transaction must be a SINGLE_TRANSACTION.
  static EthereumTransactionBundleType
  GetEthereumTransactionBundleType(ByteSpanConst encoded_transaction_bundle);
  // This is the hash used in the LedgerBlocks, the storage database, and in the API. We use
  // Keccak256 for single transactions, and BLAKE3 for transaction batches.
  static TransactionId GetSingleTransactionId(ByteSpanConst encoded_transaction_bundle);
  // This will return nullopt if the given index is not in the batch, or if the batch has too many
  // transactions to appear valid.
  NO_DISCARD static Optional<TransactionId>
  GetTransactionBatchTransactionId(const ChainParameters& chain_parameters,
                                   ByteSpanConst encoded_transaction_bundle,
                                   std::uint64_t transaction_index);
  // Given the transaction ID of a transaction from a transaction batch, this will return the index
  // of that transaction in the batch.
  static std::uint64_t GetIndexOfTransactionInBatch(const TransactionId& transaction_id);
  // Given a transaction ID, this will return the bundle ID of the bundle that contains this
  // transaction.
  static TransactionBundleId
  GetTransactionBundleIdFromTransactionId(const TransactionId& transaction_id);

  // If `skip_validation_using_sender` is set, the signature or the BLS account link will not be
  // validated, and it will be assumed to be a valid signature from the given sender.
  //
  // The returned `transaction` memory is only valid while the memory behind
  // `encoded_transaction_bundle` remains valid.
  NO_DISCARD static bool
  DecodeAndValidateSingleTransaction(const ChainParameters& chain_parameters,
                                     const VersionedProtocolParameters& versioned_parameters,
                                     ByteSpanConst encoded_transaction_bundle,
                                     Optional<Address> skip_validation_using_sender,
                                     TransactionView& transaction);
  NO_DISCARD static bool DecodeAndValidateTransactionBatch(
      const ChainParameters& chain_parameters, LedgerBlockNumber current_block_number,
      const struct SharedWorldState& world_state, ByteSpanConst encoded_transaction_bundle,
      Span<TransactionView> transactions);
  NO_DISCARD static bool
  DecodeWithoutValidatingTransactionBatch(ByteSpanConst encoded_transaction_bundle,
                                          Span<TransactionView> transactions);

  NO_DISCARD static bool SplitEthereumTransaction(
      const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
      EthereumTransactionBundleType& transaction_bundle_type, RLPValueView& rlp_transaction,
      std::vector<std::uint8_t>& signable_transaction_data, ecdsa::Signature& ecdsa_signature);

private:
  NO_DISCARD static bool UnpackEthereumTransaction(const ChainParameters& chain_parameters,
                                                   ByteSpanConst encoded_transaction_bundle,
                                                   const RLPValueView& rlp_transaction,
                                                   const Address& transaction_sender,
                                                   TransactionView& transaction);
  NO_DISCARD static bool SplitLegacyEthereumTransaction(
      const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
      RLPValueView& rlp_transaction, std::vector<std::uint8_t>& signable_transaction_data,
      ecdsa::Signature& ecdsa_signature);
  NO_DISCARD static bool UnpackLegacyEthereumTransaction(const ChainParameters& chain_parameters,
                                                         const RLPValueView& rlp_transaction,
                                                         const Address& transaction_sender,
                                                         TransactionView& transaction);
  NO_DISCARD static bool SplitEIP2930EthereumTransaction(
      const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
      RLPValueView& rlp_transaction, std::vector<std::uint8_t>& signable_transaction_data,
      ecdsa::Signature& ecdsa_signature);
  NO_DISCARD static bool UnpackEIP2930EthereumTransaction(const ChainParameters& chain_parameters,
                                                          const RLPValueView& rlp_transaction,
                                                          const Address& transaction_sender,
                                                          TransactionView& transaction);
  NO_DISCARD static bool SplitEIP1559EthereumTransaction(
      const ChainParameters& chain_parameters, ByteSpanConst encoded_transaction_bundle,
      RLPValueView& rlp_transaction, std::vector<std::uint8_t>& signable_transaction_data,
      ecdsa::Signature& ecdsa_signature);
  NO_DISCARD static bool UnpackEIP1559EthereumTransaction(const ChainParameters& chain_parameters,
                                                          const RLPValueView& rlp_transaction,
                                                          const Address& transaction_sender,
                                                          TransactionView& transaction);
  NO_DISCARD static bool ValidateAccountBLSLinkTransaction(const ChainParameters& chain_parameters,
                                                           const TransactionView& transaction);
  NO_DISCARD static bool ValidateSignatureValues(uint256 r, uint256 s);
};

struct TransactionBundleEncoder {
  static void EncodeAndSignSingleTransaction(const ChainParameters& chain_parameters,
                                             const TransactionView& transaction,
                                             const ecdsa::PrivateKey& private_key,
                                             std::vector<std::uint8_t>& output);
  static void EncodeTransactionBatch(const struct TransactionBatchView& transaction_batch,
                                     std::vector<std::uint8_t>& output);
  static void EncodeAndSignAccountBLSLinkTransaction(const ChainParameters& chain_parameters,
                                                     const crypto::PrivateKeys& sender_private_keys,
                                                     const AccountBLSLink& account_bls_link,
                                                     std::uint64_t account_nonce,
                                                     std::vector<std::uint8_t>& output);
};

}  // namespace somnia
