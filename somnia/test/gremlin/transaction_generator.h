#pragma once

#include "somnia/api/handlers/eth_api_types.h"
#include "somnia/parameters/parameters.h"
#include "somnia/test/test_user.h"

namespace somnia::gremlin {

struct TransactionGenerator {
  using Transactionkey = std::size_t;

  std::vector<std::vector<std::uint8_t>> transaction_corpus;

  TransactionGenerator();

  void LoadTransactionLog(const ChainParameters& chain_parameters,
                          std::string transaction_log_path);
  Optional<Transactionkey> TryAddRawTransaction(const ChainParameters& chain_parameters,
                                                const std::vector<std::uint8_t>& raw_transaction);
  void GenerateRawTransaction(const ChainParameters& chain_parameters,
                              std::vector<std::uint8_t>& output, const TestUser& test_user,
                              std::uint64_t nonce, Transactionkey transaction_key);
  void GenerateRandomRawTransaction(const ChainParameters& chain_parameters,
                                    std::vector<std::uint8_t>& output, const TestUser& test_user,
                                    std::uint64_t nonce);
  api::APIEthTransactionRequest
  GenerateEthTransactionRequest(const ChainParameters& chain_parameters, const TestUser& test_user,
                                std::uint64_t nonce);

  bool HasAnyTransactions() const;

private:
  ByteSpanConst GetTransactionFromCorpus(Transactionkey transaction_key) const;
  ByteSpanConst GetRandomSingleTransactionFromCorpus() const;

  static void ResignTransaction(const ChainParameters& chain_parameters,
                                const crypto::PrivateKeys& private_keys,
                                Optional<std::uint64_t> nonce_override, ByteSpanConst input_raw_tx,
                                std::vector<std::uint8_t>& output_raw_tx);

  static void SignAndJoinLegacyTransaction(const ChainParameters& chain_parameters,
                                           const ecdsa::PrivateKey& private_key,
                                           Optional<std::uint64_t> nonce_override,
                                           RLPValueView rlp_transaction,
                                           std::vector<std::uint8_t>& output);

  static void SignAndJoinEIP2930Transaction(const ChainParameters& chain_parameters,
                                            const ecdsa::PrivateKey& private_key,
                                            Optional<std::uint64_t> nonce_override,
                                            RLPValueView rlp_transaction,
                                            std::vector<std::uint8_t>& output);

  static void SignAndJoinEIP1559Transaction(const ChainParameters& chain_parameters,
                                            const ecdsa::PrivateKey& private_key,
                                            Optional<std::uint64_t> nonce_override,
                                            RLPValueView rlp_transaction,
                                            std::vector<std::uint8_t>& output);
};

}  // namespace somnia::gremlin
