#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/logging.h"
#include "somnia/state/execution_state.h"
#include "somnia/state/transaction.h"

namespace somnia {

// One of our primary execution bottlenecks is reading cold memory in ice, straight from DRAM. If we
// were able to predict which reads we need to make for a transaction ahead of time, then we could
// ask the CPU to bring that data into its L1 cache before the transaction is executed, and then
// when we go and read from ice, the data we need is in our L1 cache, making the ice read extremely
// fast (~16ns all in, compared to ~140ns from DRAM).
//
// In order to prefetch the database reads, we need to know ahead of time, without executing the
// transaction, which ice values it will read. We don't need to be completely accurate, as we are
// not DRAM throughput limited, so an unnecessary prefetch doesn't cost too much (just wasted cache
// space).
//
// Two pieces of information that we can easily prefetch is the transaction sender's
// ExecutionAccountState, and the transaction receiver's ExecutionAccountState. This is because
// these addresses are included in the TransactionView itself.
//
// What is harder to prefetch is the EVM slots that the contract ends up reading, because the keys
// depend on the contract's logic.
//
// The goal of this class is to predict the slot keys which a frequently ran contract will end up
// loading ahead of time, and then efficiently prefetch those keys just before a transaction is
// executed. We learn this by training on real executions of the contract, and learning a mapping
// from transaction data (such as sender, or parts of the call data), to EVM SLOAD keys. If the
// "inference" of this mapping is faster than waiting for DRAM, this saves execution time.
//
// ## Solidity storage keys
//
// Solidity has two main ways it uses storage slots:
//
// 1. Static data: this is single variables not in a mapping that are in your contract. Solidity
//    uses fixed integer keys to lookup these values (for example the third variable will have
//    SLOAD key 2).
//
// 2. Mappings: Solidity contracts can have a "mapping", which is effectively a hash map from some
//    key to some value. Solidity encodes these mappings using keys "keccak256(k . p)" where k is
//    the, potentially padded, key to the mapping, and p is a static integer assigned to this
//    mapping.
//
// When prefetching information for hot contracts, we are primarily interested in "mappings", as the
// static data is small in size and likely used by most transactions of this contract, so it is
// likely already in the CPU cache. Mappings on the other hand can have keys which are not
// necessarily hot, such as the receiver of an ERC-20 transfer. These keys can potentially be cold,
// and so we want to prefetch them.
//
// ## Contract storage in Somnia
//
// So how to these storage keys map to the keys into WorldState? We use the ContractStorage
// class, which is a technique used to avoid the actual keccak256 calculation that Solidity often
// uses. In order to achieve this, ContractStorage differentiates between SLOAD keys which are
// supposed to be the result of Keccak256 over some bytes, and then "raw" integer SLOAD keys. This
// requires explicity support in the EVM execution engine (to avoid evaluating the Keccak256 up
// front), which Somnia's execution provides.
//
// ## Prefetching mappings
//
// Given that Somnia is already detecting when an SLOAD key is the Keccak256 hash of a given payload
// in bytes, we can actually look at the access log of a transaction, including what keys it looked
// up, and find out what was the "k . p" byte string mentioned above.
//
// Given that `p` is a static integer, it is `k` we are then interested in predicting. This is the
// "raw" key to the Solidity mappings in the contract.
//
// ## Predicting the Solidity mapping keys
//
// So how do we predict the keys to the mappings ahead of time, just given the TransactionView?
// We use the observation that a lot of the time, the keys to the mappings are in the contract's
// function parameters, and are therefore accessible in the transaction's call data. We also allow
// the predictor to use the transaction sender, as this is often a key into a mapping too.
//
// Given that, we then get told when transactions have finished, and what keys they accessed (via
// the WorldStateModifier). For a subset of transactions, we then look to see if the `k`
// in any of the Solidity loads were present in the transaction call data, or the transaction
// sender. If so, we count this mapping in a training set, including what Solidity fixed index, `p`,
// was used.
//
// After enough samples, we then find the top N most successful mappings, and set that as the
// prefetches used for this contract.
//
// I have used "contract" liberally here, but really we are learning prefetches for contract
// _functions_, not contracts, as of course different functions look up different things. We know
// the function ID based on the first 4-bytes of the call data, which is the format that Solidity
// uses. We split up the training and prefetches based on this 4-byte function selector.
//
// ## Consistency across nodes
//
// This is effectively a micro-optimisation which saves around 100ns per ice read if prefetched
// successfully, we therefore keep this as a local optimisation to the node, meaning a node which
// does not run this will still come to the same world state (and the world state given is a const
// reference, signifying that this class cannot actually change the world state).
//
struct TransactionPrefetcher {
  // We can be notified when a transaction is executed, and we will potentially train our prefetcher
  // if we are currently training this contract.
  void TransactionExecuted(const TransactionView& transaction,
                           const WorldStateModifier& world_state_modifier) {
    total_num_executed_transaction++;
    if (total_num_executed_transaction % kExecutedTransactionSamplingRate != 0) {
      // We should not train on this transaction.
      return;
    }

    if (UNLIKELY(transaction.transaction_type != TransactionType::STANDARD_TRANSACTION)) {
      // This is not the right transaction type.
      return;
    }

    Optional<ContractFunctionId> contract_function_id = GetContractFunctionId(transaction);
    if (UNLIKELY(!contract_function_id)) {
      // We could not pull out the function ID from this transaction.
      return;
    }

    // Lookup the contract function.
    auto contract_function_it = contract_functions.find(*contract_function_id);
    if (contract_function_it == contract_functions.end()) {
      // This contract function does not exist yet. See if the account is a contract.
      auto contract_account = world_state_modifier.account_state.GetWithoutModifyingDatabase(
          contract_function_id->contract_address);
      if (contract_account && contract_account->IsContract()) {
        // This is a contract. Start training this function.
        StartTrainingContractFunction(contract_account->account_id, *contract_function_id);
      }
      return;
    }

    if (!contract_function_it->value.training_data) {
      // This contract function is not currently being trained.
      return;
    }

    // Get the contract function data.
    ContractFunctionData& contract_function_data = contract_function_it->value;

    // Collect the data sources from this transaction.
    static thread_local std::vector<BigEndianWord> data_sources;
    data_sources.clear();
    for (std::size_t i = 0; i < kMaxNumPrefetchesPerContract; i++) {
      Optional<BigEndianWord> data_source = GetDataSourceFromTransaction(transaction, i);
      if (data_source) {
        data_sources.emplace_back(*data_source);
      }
    }

    // Lookup all of the accesses, and see if any of them match the data sources.
    world_state_modifier.contract_storage_state.ForEachAccessedKey(
        [&](const ContractStorage::ContractKey& key) {
          // If this was a "type B matching" hashed key, recover what the original hashed payload
          // was.
          auto hashed_payload =
              ContractStorage::ContractKey::RecoverHashedPayloadFromTypeBMatchingKey(key);
          if (!hashed_payload) {
            // This was not a type B matching key, so we skip as we only attempt to prefetch those
            // keys.
            return;
          }

          // This was a "type B matching" hashed key, meaning it is 64-bytes and likely follows the
          // Solidity mapping format, where the first 32-bytes is the mapping key, and the second
          // 32-bytes is the constant mapping index. Extract these.
          BigEndianWord mapping_key;
          memcpy(&mapping_key, &(*hashed_payload)[0], 32);
          BigEndianWord mapping_index;
          memcpy(&mapping_index, &(*hashed_payload)[32], 32);

          // Then see if the mapping key was one of the extracted data sources.
          for (std::size_t data_source_index = 0; data_source_index < data_sources.size();
               data_source_index++) {
            if (data_sources[data_source_index] == mapping_key) {
              // This key matches one of the data sources. We can therefore construct the
              // ContractFunctionPrefetch which would have worked for this transaction.
              ContractFunctionPrefetch contract_function_prefetch;
              contract_function_prefetch.data_source_index = data_source_index;
              contract_function_prefetch.mapping_index = mapping_index;

              // And count this prefetch in the training data.
              contract_function_data.training_data
                  ->observed_prefetches[contract_function_prefetch]++;
              return;
            }
          }
        });

    // Add the sample.
    contract_function_data.training_data->total_num_samples++;
    if (contract_function_data.training_data->total_num_samples > 1024) {
      // This is enough samples. Stop training.
      StopTrainingContractFunction(*contract_function_id);
    }
  }

  // We can then attempt to prefetch the storage slots of this transaction. `prefetch_contract_key`
  // should call WorldState.contract_storage_state.PrefetchKey.
  template <typename PrefetchContractKey>
  void PrefetchTransaction(const TransactionView& transaction,
                           PrefetchContractKey&& prefetch_contract_key) const {
    // Get the contract function ID from the transaction.
    Optional<ContractFunctionId> contract_function_id = GetContractFunctionId(transaction);
    if (UNLIKELY(!contract_function_id)) {
      // We could not pull out the function ID from this transaction.
      return;
    }

    // Lookup the contract function data.
    auto contract_function_it = contract_functions.find(*contract_function_id);
    if (UNLIKELY(contract_function_it == contract_functions.end() ||
                 contract_function_it->value.prefetches.empty())) {
      // We do not have any prefetches for this contract function.
      return;
    }

    // Get the contract function data.
    const ContractFunctionData& contract_function_data = contract_function_it->value;

    // And run each of the prefetches, if they apply to this transaction.
    for (const ContractFunctionPrefetch& prefetch : contract_function_data.prefetches) {
      // Try and get the data source for this prefetch.
      Optional<BigEndianWord> data_source =
          GetDataSourceFromTransaction(transaction, prefetch.data_source_index);
      if (UNLIKELY(!data_source)) {
        // This transaction does not have enough data sources for this prefetch. Stop as the
        // prefetches are sorted by their data source index.
        break;
      }

      // Construct the hashed payload which this prefetch is for, which combines the data source
      // with the mapping index, the same way Solidity does it.
      std::array<std::uint8_t, 64> hashed_payload;

      // Copy the data source into the first 32 bytes.
      memcpy(&hashed_payload[0], &*data_source, 32);

      // Copy the mapping index into the second 32 bytes.
      memcpy(&hashed_payload[32], &prefetch.mapping_index, 32);

      // Then create the "type B matched" key for this hashed payload.
      ContractStorage::ContractKey key = ContractStorage::ContractKey::TypeBWithMatchingPayloadKey(
          contract_function_data.contract_account_id, hashed_payload);

      // And prefetch this key.
      prefetch_contract_key(key);
    }
  }

private:
  // We pull out the 32-byte function parameters of a transaction's call data, and keep them in big
  // endian. Solidity pads types under 32-bytes to 32-bytes.
  using BigEndianWord = std::array<std::uint8_t, 32>;

  // We only look at this number of 32-byte parameters in a transaction's call data. The rest of the
  // call data is ignored.
  static constexpr std::size_t kMaxBigEndianWordsInCallData = 3;

  // We prefetch the sender + any matches in the call data.
  static constexpr std::size_t kMaxNumPrefetchesPerContract = 1 + kMaxBigEndianWordsInCallData;

  // We only train on this interval of executed transactions.
  static constexpr std::size_t kExecutedTransactionSamplingRate = 16;

  struct ContractFunctionId {
    // This is the address of the contract this function  is on.
    Address contract_address;

    // This is the Solidity function selector for this function, the first 4-bytes of the call data.
    std::uint32_t function_selector;

    bool operator==(const ContractFunctionId& other) const {
      return contract_address == other.contract_address &&
          function_selector == other.function_selector;
    }
  };

  struct ContractFunctionPrefetch {
    // The index into the transaction's data sources that we should use as the mapping key for the
    // prefetch.
    std::size_t data_source_index;

    // The mapping index that this prefetch should use. This corresponds to the Solidity mapping
    // index used in the hash payloads of their mapping lookups.
    BigEndianWord mapping_index;

    bool operator==(const ContractFunctionPrefetch& other) const {
      return data_source_index == other.data_source_index && mapping_index == other.mapping_index;
    }
  };

  struct ContractFunctionPrefetchHasher {
    size_t operator()(const ContractFunctionPrefetch& element) const {
      std::size_t seed = 0;
      HashCombine(seed, element.data_source_index);
      HashCombine(seed, wyhash::default_randomised_hasher<BigEndianWord>{}(element.mapping_index));
      return seed;
    }
  };

  struct ContractFunctionTrainingData {
    std::uint64_t total_num_samples = 0;

    // When training a contract function, we count the number of valid prefetch matches that each
    // transaction could have had.
    UnorderedMap<ContractFunctionPrefetch, std::size_t, ContractFunctionPrefetchHasher>
        observed_prefetches;
  };

  struct ContractFunctionData {
    AccountId contract_account_id;

    // The prefetches that this contract function should execute with.
    SmallVector<ContractFunctionPrefetch, kMaxNumPrefetchesPerContract> prefetches;

    // When training this contract, this holds the training data;
    Optional<ContractFunctionTrainingData> training_data;
  };

  MassiveHashMap<ContractFunctionId, ContractFunctionData> contract_functions;
  std::uint64_t total_num_executed_transaction = 0;

  void StartTrainingContractFunction(AccountId account_id,
                                     const ContractFunctionId& contract_function_id) {
    // Remove the existing contract function.
    contract_functions.erase(contract_function_id);

    // Create the new contract function data.
    ContractFunctionData& contract_function_data =
        contract_functions.insert(contract_function_id, {})->value;
    contract_function_data.contract_account_id = account_id;

    // Create the training data.
    contract_function_data.training_data.emplace();
  }

  void StopTrainingContractFunction(const ContractFunctionId& contract_function_id) {
    RELEASE_ASSERT(contract_functions.count(contract_function_id));

    // Get the contract function data.
    ContractFunctionData& contract_function_data = contract_functions.at(contract_function_id);
    RELEASE_ASSERT(contract_function_data.training_data);

    // Sort the contract function prefetches by their frequency, largest first.
    std::vector<std::pair<std::size_t, ContractFunctionPrefetch>> prefetcher_counts;
    for (const auto& [prefetch, frequency] :
         contract_function_data.training_data->observed_prefetches) {
      prefetcher_counts.emplace_back(frequency, prefetch);
    }
    std::sort(prefetcher_counts.begin(), prefetcher_counts.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });

    // Then pick the top N best prefetches.
    contract_function_data.prefetches.clear();
    for (std::size_t i = 0; i < prefetcher_counts.size() && i < kMaxNumPrefetchesPerContract; i++) {
      double effectiveness = static_cast<double>(prefetcher_counts[i].first) /
          static_cast<double>(contract_function_data.training_data->total_num_samples);
      if (effectiveness < 0.8) {
        // This is not effective enough.
        spdlog::info("Skipping prefetch due to low effectiveness {}", effectiveness);
        continue;
      }

      contract_function_data.prefetches.emplace_back(prefetcher_counts[i].second);
      spdlog::info("Adding learnt prefetch with effectiveness {}", effectiveness);
    }

    // Then sort the prefetches by their data source index.
    std::sort(
        contract_function_data.prefetches.begin(), contract_function_data.prefetches.end(),
        [](const auto& a, const auto& b) { return a.data_source_index < b.data_source_index; });

    // And clear the training data.
    contract_function_data.training_data.reset();

    spdlog::info("Learnt {} prefetches", contract_function_data.prefetches.size());
  }

  static Optional<ContractFunctionId> GetContractFunctionId(const TransactionView& transaction) {
    // We can only get the function ID if the call data at least has 4-bytes which we can interpret
    // as the function selector.
    if (UNLIKELY(transaction.data.size() < 4)) {
      return std::nullopt;
    }

    ContractFunctionId id;
    id.contract_address = transaction.to;
    static_assert(sizeof(id.function_selector) == 4);
    memcpy(&id.function_selector, &transaction.data[0], 4);
    return id;
  }

  // A "data source" is the data that we can pull out of a transaction as a potential key to our
  // prefetcher. This is currently the transaction sender and the first three 32-byte parameters in
  // the call data, after the 4-byte function selector.
  static Optional<BigEndianWord> GetDataSourceFromTransaction(const TransactionView& transaction,
                                                              std::size_t data_source_index) {
    DEBUG_ASSERT(data_source_index < kMaxNumPrefetchesPerContract);

    if (data_source_index == 0) {
      // The first data source is the sender address.
      BigEndianWord data_source = {};
      static_assert(sizeof(Address) == 20);
      memcpy(&data_source[12], &transaction.from, 20);
      return data_source;
    }

    // The remaining data sources are the 32-byte parameter chunks after the 4-byte function
    // signature in Solidity's function ABI.
    std::size_t call_data_byte_offset = 4 + (data_source_index - 1) * 32;
    if (UNLIKELY(call_data_byte_offset + 32 > transaction.data.size())) {
      // We do not have enough call data for this data source.
      return std::nullopt;
    }

    // Copy out the data source from the call data.
    BigEndianWord data_source;
    memcpy(&data_source, &transaction.data[call_data_byte_offset], 32);
    return data_source;
  }
};

}  // namespace somnia