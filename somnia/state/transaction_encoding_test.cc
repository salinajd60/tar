#include "transaction_encoding.h"

#include "somnia/parameters/protocol_parameters.h"

#include "fuzztest/fuzztest.h"
#include "somnia/lib/json.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include "somnia/test/transaction_generator.h"
#include "somnia/test/transaction_generators/erc20_token.h"
#include "transaction_batch.h"

#include <gtest/gtest.h>

using namespace somnia;

TEST(TransactionEncoding, EncodeAndValidateSingleTransaction) {
  crypto::PrivateKeys private_keys = crypto::PrivateKeys::GenerateNonRandomKeys(0);
  crypto::PublicKeys public_keys = private_keys.GetPublicKeys();
  auto address = public_keys.GetAddress();
  ChainParameters chain_parameters;
  VersionedProtocolParameters versioned_parameters;

  // Create a transaction.
  TransactionOwned transaction;
  transaction.from = address;
  transaction.nonce = 1;
  transaction.to = AddressFromInt(100);
  transaction.execution_gas_limit = 1000000;
  transaction.value = 50;
  transaction.data = StringToBytes("hello");
  transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;

  // Encode and sign the transaction.
  std::vector<std::uint8_t> encoded_transaction_bundle;
  TransactionBundleEncoder::EncodeAndSignSingleTransaction(
      chain_parameters, transaction, private_keys.GetECDSAPrivateKey(), encoded_transaction_bundle);

  // Make sure the transaction type is correct.
  ASSERT_EQ(TransactionBundleDecoder::GetTransactionBundleType(encoded_transaction_bundle),
            TransactionBundleType::SINGLE_TRANSACTION);

  // Make sure the number of transaction atoms is correct.
  ASSERT_EQ(TransactionBundleDecoder::GetNumTransactions(encoded_transaction_bundle), 1);

  // Make sure the validation gas is correct.
  ASSERT_EQ(TransactionBundleDecoder::GetValidationGas(chain_parameters, versioned_parameters,
                                                       encoded_transaction_bundle),
            chain_parameters.protocol_parameters.ecdsa_validation_gas);

  // Decode and validate the transaction.
  TransactionView decoded_transaction;
  bool result = TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
      chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
      encoded_transaction_bundle, std::nullopt, decoded_transaction);
  ASSERT_TRUE(result);
  ASSERT_EQ(decoded_transaction.from, transaction.from);
  ASSERT_EQ(decoded_transaction.to, transaction.to);
  ASSERT_EQ(decoded_transaction.nonce, 1);
  ASSERT_EQ(decoded_transaction.execution_gas_limit, 1000000);
  ASSERT_EQ(decoded_transaction.value, 50);
  ASSERT_EQ(BytesToString(decoded_transaction.data), "hello");
  ASSERT_EQ(decoded_transaction.transaction_type, TransactionType::STANDARD_TRANSACTION);
  ASSERT_EQ(TransactionBatchView::GetTransactionHashUsedForSigning(decoded_transaction),
            TransactionBatchView::GetTransactionHashUsedForSigning(transaction));
}

TEST(TransactionEncoding, DecodeEIP2930) {
  // This is an example EIP-2930 transaction from:
  // https://etherscan.io/getRawTx?tx=0x6a61a585e017fae224cb8370b5aa049260e4f55afb11d4d47eda61cf8eaa7f39
  std::vector<std::uint8_t> encoded_transaction_bundle = HexToBytes(
      "0x01f9018e0181ea8502992996378307417f94bcb4e4bcc41ab1494a3eb3456ed4edb8da5d46e480b901243d0e3e"
      "c5000000000000000000000000000000000000000000000000000003a06b4783e500000000000000000000000000"
      "00000000000000000000000001f5640bddb9ac000000000000000000000000000000000000000000000000000000"
      "00000000c000000000000000000000000060adac4e3c9020fae7480cfcef862796e17f70f0000000000000000000"
      "00000000000000000000000000000000000194191039f20000000000000000000000007a250d5630b4cf539739df"
      "2c5dacb4c659f2488d00000000000000000000000000000000000000000000000000000000000000020000000000"
      "00000000000000956907257d3debaf93a75c75c3f824fc831efa4b000000000000000000000000c02aaa39b223fe"
      "8d0a0e5c4f27ead9083c756cc2c080a03e95dc7143c0a79dfeade2c523d3f4a46c511609ecf3d4c3886426693b4f"
      "c9a0a045226bce115931292cc14a8fab3f842f35f437679b859faa23011d02eedeadf3");

  // Decode and validate the transaction.
  ChainParameters chain_parameters;
  chain_parameters.protocol_parameters.chain_id = 1;
  chain_parameters.protocol_parameters.ForEachVersionedParameters(
      [](auto& versioned_parameters) { versioned_parameters.base_execution_gas_price = 1; });
  TransactionView decoded_transaction;
  bool result = TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
      chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
      encoded_transaction_bundle, std::nullopt, decoded_transaction);
  ASSERT_TRUE(result);
  ASSERT_EQ(decoded_transaction.from,
            HexToArray<Address>("0x60aDac4E3c9020FaE7480cFcef862796e17f70F0"));
  ASSERT_EQ(decoded_transaction.to,
            HexToArray<Address>("0xBcb4E4BCc41aB1494A3eb3456ed4Edb8dA5D46E4"));
  ASSERT_EQ(decoded_transaction.nonce, 234);
  ASSERT_EQ(decoded_transaction.execution_gas_limit, 475519);
  ASSERT_EQ(decoded_transaction.value, 0);
  ASSERT_EQ(
      std::vector(decoded_transaction.data.begin(), decoded_transaction.data.end()),
      HexToBytes(
          "0x3d0e3ec5000000000000000000000000000000000000000000000000000003a06b4783e500000000000000"
          "00000000000000000000000000000000000001f5640bddb9ac00000000000000000000000000000000000000"
          "000000000000000000000000c000000000000000000000000060adac4e3c9020fae7480cfcef862796e17f70"
          "f000000000000000000000000000000000000000000000000000000194191039f20000000000000000000000"
          "007a250d5630b4cf539739df2c5dacb4c659f2488d0000000000000000000000000000000000000000000000"
          "000000000000000002000000000000000000000000956907257d3debaf93a75c75c3f824fc831efa4b000000"
          "000000000000000000c02aaa39b223fe8d0a0e5c4f27ead9083c756cc2"));
  ASSERT_EQ(decoded_transaction.transaction_type, TransactionType::STANDARD_TRANSACTION);
}

TEST(TransactionEncoding, DecodeEIP1559) {
  // This is an example EIP-1559 transaction from:
  // https://etherscan.io/getRawTx?tx=0x7503be801a5360a186c0a69ea46f4886161406753166da6a6d6e3cec980aa4c3
  std::vector<std::uint8_t> encoded_transaction_bundle = HexToBytes(
      "0x02f8b00102843b9aca00850174876e8082b49194dac17f958d2ee523a2206206994597c13d831ec780b844a905"
      "9cbb000000000000000000000000a9d1e08c7793af67e9d92fe308d5697fb81d3e43000000000000000000000000"
      "0000000000000000000000000000000010836926c080a0d97af381fd2929df7d20a7a73ccb5805765bb8de76005a"
      "ac22cd8275d157c7f4a043ba5c3751e9460e4109d05b348713b0a1ddd13718c82170f2604fc3c62207c2");

  // Decode and validate the transaction.
  ChainParameters chain_parameters;
  chain_parameters.protocol_parameters.chain_id = 1;
  chain_parameters.protocol_parameters.ForEachVersionedParameters(
      [](auto& versioned_parameters) { versioned_parameters.base_execution_gas_price = 1; });
  TransactionView decoded_transaction;
  bool result = TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
      chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
      encoded_transaction_bundle, std::nullopt, decoded_transaction);
  ASSERT_TRUE(result);
  ASSERT_EQ(decoded_transaction.from,
            HexToArray<Address>("0x49cE21Bfc5b0DC9C0084D1DC0FBC2f3cD248168D"));
  ASSERT_EQ(decoded_transaction.to,
            HexToArray<Address>("0xdAC17F958D2ee523a2206206994597C13D831ec7"));
  ASSERT_EQ(decoded_transaction.nonce, 2);
  ASSERT_EQ(decoded_transaction.execution_gas_limit, 46225);
  ASSERT_EQ(decoded_transaction.value, 0);
  ASSERT_EQ(std::vector(decoded_transaction.data.begin(), decoded_transaction.data.end()),
            HexToBytes("0xa9059cbb000000000000000000000000a9d1e08c7793af67e9d92fe308d5697fb81d3e430"
                       "000000000000000000000000000000000000000000000000000000010836926"));
  ASSERT_EQ(decoded_transaction.transaction_type, TransactionType::STANDARD_TRANSACTION);
}

TEST(TransactionEncoding, EncodeAndValidateTransactionBatch) {
  // Create a test user set.
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(0, 10);

  // Then build a transaction batch.
  ChainParameters chain_parameters;
  chain_parameters.protocol_parameters.allow_transaction_batches = true;
  VersionedProtocolParameters versioned_parameters;
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  SingletonKey singleton_key;
  world_state_modifier.singleton_state.CreateValue(singleton_key).value();
  TransactionBatchBuilder transaction_batch_builder{chain_parameters};

  // Link the BLS keys for all users.
  const LedgerBlockNumber kBlsLinkBlockNumber = 1;
  LedgerBlockNumber bls_link_usable_block_number =
      kBlsLinkBlockNumber + chain_parameters.protocol_parameters.bls_link_usability_delay;
  for (const auto& user : test_user_set) {
    EXPECT(world_state_modifier.GetOrCreateAccountHandleView(user.address));
    ASSERT_TRUE(world_state_modifier.LinkAccountBLSKey(
        1, user.address,
        bls::pop::ProofOfPossessedPublicKey::UnsafeUnvalidatedPublicKey(
            user.public_keys->GetBLSPublicKey())));
  }

  // And add random transactions from each user.
  ERC20TransactionGenerator transaction_generator;
  std::vector<TransactionOwned> transactions;
  for (std::size_t i = 0; i < 20; i++) {
    // Create the transaction.
    TransactionOwned transaction =
        transaction_generator.CreateRandomTransaction(test_user_set, test_user_set);

    // Make the nonce unique.
    transaction.nonce = i;

    // And sign it.
    ecdsa::Signature non_merkle_signature = ecdsa::CreateSignature(
        TransactionBatchView::GetTransactionHashUsedForSigning(transaction),
        test_user_set.GetTestUser(transaction.from).private_keys->GetECDSAPrivateKey());

    // And add it to the batch.
    transaction_batch_builder.AddTransaction(transaction, non_merkle_signature);

    // And remember the transaction.
    transactions.emplace_back(transaction);
  }

  // Then finalise the batch.
  transaction_batch_builder.Finalise();

  // And build the batch.
  TransactionBatchView transaction_batch = transaction_batch_builder.BuildBatchView(world_state);

  // Then encode this batch.
  std::vector<std::uint8_t> encoded_batch;
  TransactionBundleEncoder::EncodeTransactionBatch(transaction_batch, encoded_batch);

  // Make sure the transaction type is correct.
  ASSERT_EQ(TransactionBundleDecoder::GetTransactionBundleType(encoded_batch),
            TransactionBundleType::TRANSACTION_BATCH);

  // Make sure the number of transaction atoms is correct.
  ASSERT_EQ(TransactionBundleDecoder::GetNumTransactions(encoded_batch), transactions.size());

  // Make sure the validation gas is correct.
  ASSERT_EQ(TransactionBundleDecoder::GetValidationGas(chain_parameters, versioned_parameters,
                                                       encoded_batch),
            transaction_batch.validation_gas);

  // Decode and validate the batch.
  std::vector<TransactionView> decoded_transactions;
  decoded_transactions.resize(transactions.size());
  bool result = TransactionBundleDecoder::DecodeAndValidateTransactionBatch(
      chain_parameters, bls_link_usable_block_number, world_state, encoded_batch,
      decoded_transactions);
  ASSERT_TRUE(result);

  // Make sure the set of decoded transactions match (but they can be in a different order.
  OrderedSet<Hash> decoded_transaction_hash_set;
  for (std::size_t i = 0; i < transactions.size(); i++) {
    Hash transaction_hash =
        TransactionBatchView::GetTransactionHashUsedForSigning(decoded_transactions[i]);
    decoded_transaction_hash_set.emplace(transaction_hash);
  }
  ASSERT_EQ(decoded_transaction_hash_set.size(), transactions.size());
  for (const auto& transaction : transactions) {
    ASSERT_TRUE(decoded_transaction_hash_set.count(
        TransactionBatchView::GetTransactionHashUsedForSigning(transaction)));
  }
}

// This is the format of the test files used in the Ethereum tests below. The JSONs are from
// https://github.com/ethereum/tests/tree/develop/TransactionTests.
struct TestJSON {
  struct ForkResult {
    Optional<std::string> exception;
    Optional<Hash> hash;
    Optional<Address> sender;
    json::Quantity<std::uint64_t> intrinsicGas;
  };

  json::HexEncodedBytes txbytes;
  std::map<std::string, ForkResult> result;
};
using TestsJSON = std::map<std::string, TestJSON>;

TEST(TransactionEncoding, EthereumTests) {
  // This test loads all of the TransactionTests from
  // https://github.com/ethereum/tests/tree/develop/TransactionTests and tests them against our
  // decoder.
  std::vector<std::string> test_file_paths;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(
           "external/_main~_repo_rules~ethereum_tests/TransactionTests")) {
    if (entry.is_regular_file() && entry.path().extension() == ".json") {
      test_file_paths.push_back(entry.path());
    }
  }
  spdlog::info("Running {} test files.", test_file_paths.size());

  // We skip some tests which are not relevant.
  UnorderedSet<std::string> skip_list = {
      // These tests rely on zero and non-zero call data bytes being charged different gas, which
      // Somnia does not support.
      "DataTestEnoughGasInitCode", "DataTestSufficientGas2028",
      // These tests expect invalid access list data to fail the transaction, but Somnia currently
      // ignores the access list data, as it is not supported.
      "accessList0AddressPrefix00", "accessListAddressGreaterThan20", "accessListAddressLessThan20",
      "accessListStorage0x0001", "accessListStorageOver32Bytes", "accessListStoragePrefix00",
      // These tests expect invalid priority fee data to fail the transaction, but Somnia currently
      // ignores the priority fee data, as it is not supported.
      "maxPriorityFeePerGas00prefix", "maxPriorityFeePerGass32BytesValue",
      "maxPriorityFeePerGasOverflow",
      // These tests use gas limits or prices that are above the overflow checks that Somnia uses.
      "TransactionWithHighGasPrice", "TransactionWithHighValue", "V_equals38",
      "TransactionWithHighGasLimit63", "TransactionWithHighGasLimit63Minus1",
      "TransactionWithHighGasLimit63Plus1", "TransactionWithHighGasLimit64Minus1",
      "GasLimitPriceProductOverflowtMinusOne", "GasLimitPriceProductOverflowPlusOne",
      "TransactionException.GASLIMIT_PRICE_PRODUCT_OVERFLOW", "String10MbData"};

  // Create the chain parameters with Ethereum parameters.
  ChainParameters chain_parameters;
  VersionedProtocolParameters versioned_parameters;
  chain_parameters.protocol_parameters.chain_id = 1;
  chain_parameters.protocol_parameters.maximum_contract_initcode_size = 49152;
  HardForkBlockParameters::ApplyEthereumGasParameters(versioned_parameters);

  for (const std::string& test_file_path : test_file_paths) {
    // Load the test JSON file.
    spdlog::info("Loading test file {}", test_file_path);
    TestsJSON tests;
    json::DeserialiseJSONChecked(ReadStringFile(test_file_path), tests);

    // Then iterate through each test.
    for (const auto& [test_name, test] : tests) {
      if (skip_list.contains(test_name)) {
        spdlog::info("Skipping test {} from {}", test_name, test_file_path);
        continue;
      }
      spdlog::info("Running test {} from {}", test_name, test_file_path);

      // This must be a single transaction.
      RELEASE_ASSERT(TransactionBundleDecoder::GetTransactionBundleType(test.txbytes.data) ==
                     TransactionBundleType::SINGLE_TRANSACTION);

      // Decode the transaction as a single transaction.
      TransactionView transaction;
      bool valid = TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
          chain_parameters, versioned_parameters, test.txbytes.data, std::nullopt, transaction);

      // Load the Cancun test result. Note that one test mispells Cancun.....
      RELEASE_ASSERT(test.result.contains("Cancun") || test.result.contains("Cancnun"));
      const TestJSON::ForkResult& result =
          test.result.contains("Cancun") ? test.result.at("Cancun") : test.result.at("Cancnun");

      // The validity must match.
      ASSERT_EQ(valid, !result.exception.has_value());

      if (valid) {
        // The transaction is valid. Verify the included transaction information.
        RELEASE_ASSERT(result.hash);
        RELEASE_ASSERT(result.sender);
        ASSERT_EQ(*result.hash,
                  TransactionBundleDecoder::GetSingleTransactionId(test.txbytes.data));
        ASSERT_EQ(transaction.from, *result.sender);
      }
    }
  }
}

void RunFuzzer(const std::vector<std::uint8_t>& buffer) {
  ChainParameters chain_parameters;

  TransactionBundleType transaction_bundle_type =
      TransactionBundleDecoder::GetTransactionBundleType(buffer);

  if (transaction_bundle_type == TransactionBundleType::SINGLE_TRANSACTION) {
    TransactionView decoded_transaction;
    ALLOW_UNUSED(TransactionBundleDecoder::DecodeAndValidateSingleTransaction(
        chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters(),
        buffer, std::nullopt, decoded_transaction));
  } else {
    std::vector<TransactionView> decoded_transactions;
    WorldState world_state{chain_parameters};
    ALLOW_UNUSED(TransactionBundleDecoder::DecodeAndValidateTransactionBatch(
        chain_parameters, 1, world_state, buffer, decoded_transactions));
  }
}

FUZZ_TEST(TransactionEncoding, RunFuzzer);