#include "somnia/test/gremlin/transaction_generator.h"

#include "somnia/state/transaction_encoding.h"
#include "somnia/test/gremlin/transaction_log_reader.h"
#include "somnia/test/test_user.h"
#include "transaction_generator.h"

namespace somnia::gremlin {

TransactionGenerator::TransactionGenerator() {}

void TransactionGenerator::LoadTransactionLog(const ChainParameters& chain_parameters,
                                              std::string transaction_log_path) {
  TransactionLogReader log_reader{transaction_log_path};

  std::size_t count = 0;
  std::size_t skipped_count = 0;
  std::size_t bytes = 0;
  while (true) {
    std::vector<std::uint8_t> raw_tx;
    if (log_reader.ReadRawTransaction(raw_tx)) {
      bytes += raw_tx.size();

      auto success = TryAddRawTransaction(chain_parameters, raw_tx);

      if (!success) {
        ++skipped_count;
      } else {
        ++count;
      }

    } else {
      break;
    }
  }

  spdlog::info("Loaded {} transactions ({} bytes) from transaction log {} (skipped {})", count,
               bytes, transaction_log_path, skipped_count);
}

Optional<TransactionGenerator::Transactionkey>
TransactionGenerator::TryAddRawTransaction(const ChainParameters& chain_parameters,
                                           const std::vector<std::uint8_t>& raw_transaction) {
  // We currently only allow single transactions that can be decoded. (i.e. we don't include
  // transaction batches, and 'invalid' transactions).
  switch (TransactionBundleDecoder::GetTransactionBundleType(raw_transaction)) {
  case TransactionBundleType::SINGLE_TRANSACTION: {
    TransactionView transaction_view;
    if (!TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
            chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
            raw_transaction, ZeroAddress(), transaction_view)) {
      // We filter this transaction out
      return std::nullopt;
    }
    break;
  }
  case TransactionBundleType::TRANSACTION_BATCH: {
    return std::nullopt;
    break;
  }
  }

  TransactionGenerator::Transactionkey new_transaction_key = transaction_corpus.size();
  transaction_corpus.emplace_back(std::move(raw_transaction));
  return new_transaction_key;
}

ByteSpanConst TransactionGenerator::GetTransactionFromCorpus(Transactionkey transaction_key) const {
  RELEASE_ASSERT(!transaction_corpus.empty() && "Transaction corpus needs to not be empty.");
  return transaction_corpus[transaction_key];
}

ByteSpanConst TransactionGenerator::GetRandomSingleTransactionFromCorpus() const {
  RELEASE_ASSERT(!transaction_corpus.empty() && "Transaction corpus needs to not be empty.");
  while (true) {
    // Pick a random transaction from corpus
    std::size_t transaction_index = RandomInteger<std::size_t>(0, transaction_corpus.size() - 1);
    const std::vector<std::uint8_t>& transaction = transaction_corpus[transaction_index];

    // Ensure we have a Ethereum transaction
    TransactionBundleType tx_type = TransactionBundleDecoder::GetTransactionBundleType(transaction);
    if (tx_type == TransactionBundleType::SINGLE_TRANSACTION) {
      // If this is a single transaction, return it.
      return transaction;
    }
    // otherwise loop and pick another.
  }
}

void TransactionGenerator::GenerateRawTransaction(
    const ChainParameters& chain_parameters, std::vector<std::uint8_t>& output,
    const TestUser& test_user, std::uint64_t nonce,
    TransactionGenerator::Transactionkey transaction_key) {
  // Get the specified transaction from the corpus.
  ByteSpanConst transaction = GetTransactionFromCorpus(transaction_key);

  // Resign it with the given user
  ResignTransaction(chain_parameters, *test_user.private_keys, nonce, transaction, output);
}

void TransactionGenerator::GenerateRandomRawTransaction(const ChainParameters& chain_parameters,
                                                        std::vector<std::uint8_t>& output,
                                                        const TestUser& test_user,
                                                        std::uint64_t nonce) {
  // Pick a random transaction from corpus
  ByteSpanConst transaction = GetRandomSingleTransactionFromCorpus();

  // Resign it with the given user
  ResignTransaction(chain_parameters, *test_user.private_keys, nonce, transaction, output);
}

api::APIEthTransactionRequest TransactionGenerator::GenerateEthTransactionRequest(
    const ChainParameters& chain_parameters, const TestUser& test_user, std::uint64_t nonce) {
  // Pick a random transaction from corpus
  ByteSpanConst encoded_transaction = GetRandomSingleTransactionFromCorpus();

  // Decode it.
  TransactionView transaction;
  RELEASE_ASSERT(TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
      chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
      encoded_transaction, test_user.address, transaction));

  // Override nonce.
  transaction.nonce = nonce;

  // Convert to APIEthTransactionRequest.
  return api::APIEthTransactionRequest::OwnedFromTransactionView(transaction);
}

bool TransactionGenerator::HasAnyTransactions() const {
  return !transaction_corpus.empty();
}

void TransactionGenerator::ResignTransaction(const ChainParameters& chain_parameters,
                                             const crypto::PrivateKeys& private_keys,
                                             Optional<std::uint64_t> nonce_override,
                                             ByteSpanConst input_raw_tx,
                                             std::vector<std::uint8_t>& output_raw_tx) {
  // Ensure we have a Ethereum transaction
  TransactionBundleType tx_type = TransactionBundleDecoder::GetTransactionBundleType(input_raw_tx);
  RELEASE_ASSERT(tx_type == TransactionBundleType::SINGLE_TRANSACTION);

  // Split up transaction to get the signable portion.
  EthereumTransactionBundleType transaction_bundle_type;
  RLPValueView rlp_transaction;
  std::vector<std::uint8_t> signable_transaction_data;
  ecdsa::Signature old_signature;
  RELEASE_ASSERT(TransactionBundleDecoder::SplitEthereumTransaction(
      chain_parameters, input_raw_tx, transaction_bundle_type, rlp_transaction,
      signable_transaction_data, old_signature));

  // Join transaction back together.
  switch (transaction_bundle_type) {
  case EthereumTransactionBundleType::LEGACY:
    SignAndJoinLegacyTransaction(chain_parameters, private_keys.GetECDSAPrivateKey(),
                                 nonce_override, std::move(rlp_transaction), output_raw_tx);
    break;
  case EthereumTransactionBundleType::ACCESS_LIST:
    SignAndJoinEIP2930Transaction(chain_parameters, private_keys.GetECDSAPrivateKey(),
                                  nonce_override, std::move(rlp_transaction), output_raw_tx);
    break;
  case EthereumTransactionBundleType::DYNAMIC_FEE:
    SignAndJoinEIP1559Transaction(chain_parameters, private_keys.GetECDSAPrivateKey(),
                                  nonce_override, std::move(rlp_transaction), output_raw_tx);
    break;
  default:
    RELEASE_ASSERT(false);
  }
}

void TransactionGenerator::SignAndJoinLegacyTransaction(const ChainParameters& chain_parameters,
                                                        const ecdsa::PrivateKey& private_key,
                                                        Optional<std::uint64_t> nonce_override,
                                                        RLPValueView rlp_transaction,
                                                        std::vector<std::uint8_t>& output) {
  RELEASE_ASSERT(rlp_transaction.list.size() == 9 || rlp_transaction.list.size() == 6);
  static thread_local std::array<std::vector<std::uint8_t>, 4> storage{};
  static thread_local std::vector<std::uint8_t> signature_payload;

  // Apply nonce override.
  if (nonce_override.has_value()) {
    // In legacy transactions, the first field is the nonce.
    rlp_transaction.list[0] = RLPValueView::FromStaticNumber(*nonce_override, storage[0]);
  }

  // Encode to get signature payload.
  RLPEncoder::Encode(rlp_transaction, signature_payload);

  // Hash and sign it.
  Hash hash_to_sign = Keccak256::HashData(signature_payload);
  ecdsa::Signature signature = ecdsa::CreateSignature(hash_to_sign, private_key);

  // Extract the components.
  bool v;
  uint256 r;
  uint256 s;
  ecdsa::BreakSignatureIntoParts(signature, v, r, s);

  if (rlp_transaction.list.size() == 6) {
    // This is a pre-EIP-155 transaction.

    // And then set these components into the rlp transaction.
    rlp_transaction.list[6] = RLPValueView::FromStaticNumber(v ? 28 : 27, storage[1]);
    rlp_transaction.list[7] = RLPValueView::FromStaticNumber(r, storage[2]);
    rlp_transaction.list[8] = RLPValueView::FromStaticNumber(s, storage[3]);
  } else {
    // This is a post-EIP-155 transaction.

    // And then set these components into the rlp transaction.
    rlp_transaction.list[6] = RLPValueView::FromStaticNumber(
        chain_parameters.protocol_parameters.chain_id * 2 + 35 + (v ? 1 : 0), storage[1]);
    rlp_transaction.list[7] = RLPValueView::FromStaticNumber(r, storage[2]);
    rlp_transaction.list[8] = RLPValueView::FromStaticNumber(s, storage[3]);
  }

  // And encode the transaction, including the signature, into the output.
  RLPEncoder::Encode(rlp_transaction, output);
}

void TransactionGenerator::SignAndJoinEIP2930Transaction(const ChainParameters& chain_parameters,
                                                         const ecdsa::PrivateKey& private_key,
                                                         Optional<std::uint64_t> nonce_override,
                                                         RLPValueView rlp_transaction,
                                                         std::vector<std::uint8_t>& output) {
  RELEASE_ASSERT(rlp_transaction.list.size() == 8 &&
                 "rlp_transaction should represent the signature payload for EIP2930");
  static thread_local std::array<std::vector<std::uint8_t>, 4> storage{};
  static thread_local std::vector<std::uint8_t> signature_payload;

  // Apply nonce override.
  if (nonce_override.has_value()) {
    // In EIP2930 transactions, the second field is the nonce.
    rlp_transaction.list[1] = RLPValueView::FromStaticNumber(*nonce_override, storage[0]);
  }

  // Encode to get signature payload.
  signature_payload.clear();
  signature_payload.emplace_back(0x01);
  RLPEncoder::EncodeIntoOutput(rlp_transaction, signature_payload);

  // Hash it and sign it.
  Hash hash_to_sign = Keccak256::HashData(signature_payload);
  ecdsa::Signature signature = ecdsa::CreateSignature(hash_to_sign, private_key);

  // Extract the components and put them in the transaction.
  bool v;
  uint256 r;
  uint256 s;
  ecdsa::BreakSignatureIntoParts(signature, v, r, s);

  // And then set these components into the rlp transaction.
  rlp_transaction.list.resize(11);
  rlp_transaction.list[8] = RLPValueView::FromStaticNumber(v, storage[1]);
  rlp_transaction.list[9] = RLPValueView::FromStaticNumber(r, storage[2]);
  rlp_transaction.list[10] = RLPValueView::FromStaticNumber(s, storage[3]);

  // And encode the transaction, including the signature, into the output.
  output.clear();
  output.emplace_back(0x01);
  RLPEncoder::EncodeIntoOutput(rlp_transaction, output);
}

void TransactionGenerator::SignAndJoinEIP1559Transaction(const ChainParameters& chain_parameters,
                                                         const ecdsa::PrivateKey& private_key,
                                                         Optional<std::uint64_t> nonce_override,
                                                         RLPValueView rlp_transaction,
                                                         std::vector<std::uint8_t>& output) {
  RELEASE_ASSERT(rlp_transaction.list.size() == 9 &&
                 "RLP transaction should represent the signature payload for EIP1559.");
  static thread_local std::array<std::vector<std::uint8_t>, 4> storage{};
  static thread_local std::vector<std::uint8_t> signature_payload;

  // Apply nonce override.
  if (nonce_override.has_value()) {
    // In EIP1559 transactions, the second field is the nonce.
    rlp_transaction.list[1] = RLPValueView::FromStaticNumber(*nonce_override, storage[0]);
  }

  // Encode to get signature payload.
  signature_payload.clear();
  signature_payload.emplace_back(0x02);
  RLPEncoder::EncodeIntoOutput(rlp_transaction, signature_payload);

  // Hash it and sign it.
  Hash hash_to_sign = Keccak256::HashData(signature_payload);
  ecdsa::Signature signature = ecdsa::CreateSignature(hash_to_sign, private_key);

  // Extract the components and put them in the transaction.
  bool v;
  uint256 r;
  uint256 s;
  ecdsa::BreakSignatureIntoParts(signature, v, r, s);

  // And then set these components into the rlp transaction.
  rlp_transaction.list.resize(12);
  rlp_transaction.list[9] = RLPValueView::FromStaticNumber(v, storage[1]);
  rlp_transaction.list[10] = RLPValueView::FromStaticNumber(r, storage[2]);
  rlp_transaction.list[11] = RLPValueView::FromStaticNumber(s, storage[3]);

  // And encode the transaction, including the signature, into the output.
  output.clear();
  output.emplace_back(0x2);
  RLPEncoder::EncodeIntoOutput(rlp_transaction, output);
}

}  // namespace somnia::gremlin