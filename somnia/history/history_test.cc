#include "historical_state_executor.h"
#include "history_writer.h"
#include "somnia/history/history_reader.h"
#include "somnia/test/common.h"

#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <vector>

using namespace somnia;
using namespace somnia::history;

using ::testing::ElementsAre;

struct HistoryTest : ::testing::Test {
  ChainParameters chain_parameters = [] {
    ChainParameters parameters;
    parameters.local_parameters.enable_historical_state_indices = true;
    return parameters;
  }();
  VersionedProtocolParameters versioned_parameters;
  StorageDatabase storage_database{NewTestWorkDir("history"), {}};
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  HistoryStateSubscriber state_subscriber;
  HistoryReader history_reader{chain_parameters, storage_database};
  HistoricalStateExecutor historical_state_executor{chain_parameters, history_reader,
                                                    storage_database, world_state};
  LedgerBlock starting_ledger_block = [&] {
    LedgerBlock ledger_block;
    ledger_block.consensus_block.block_number = 0;
    ledger_block.ledger_block_hash = ledger_block.CalculateHash(chain_parameters);
    return ledger_block;
  }();
  HistoryWriter history_writer{chain_parameters, storage_database, world_state, state_subscriber,
                               starting_ledger_block};
  std::vector<LedgerBlock> finished_blocks;
  std::vector<HistoryStateSubscriber::FinishedLog> finished_logs;
  std::vector<HistoryStateSubscriber::FinishedTransaction> finished_transactions;
  std::uint64_t next_transaction_nonce = 0;

  HistoryTest() {
    // Subscribe to all blocks, logs and transactions.
    std::lock_guard guard{state_subscriber.GetSubscriptionLock()};
    state_subscriber.ReaderThread_SetIsSubscribedToBlocks(guard, true);
    state_subscriber.ReaderThread_SetIsSubscribedToAllTransactions(guard, true);
    state_subscriber.ReaderThread_SetIsSubscribedToAllLogs(guard, true);

    // Create the singleton state.
    SingletonKey singleton_key;
    EXPECT(world_state_modifier.singleton_state.CreateValue(singleton_key));
  }

  void CollectSubscriberMessages() {
    state_subscriber.ReaderThread_ProcessFinishedResults(
        [&](LedgerBlock ledger_block, Span<const HistoryStateSubscriber::FinishedLog> logs,
            std::uint64_t) {
          finished_blocks.emplace_back(ledger_block);
          finished_logs.insert(finished_logs.end(), logs.begin(), logs.end());
        },
        [&](Span<const HistoryStateSubscriber::FinishedTransaction> transactions) {
          finished_transactions.insert(finished_transactions.end(), transactions.begin(),
                                       transactions.end());
        });
  }

  TransactionId ExecuteSingleTransaction(const ConsensusBlock& consensus_block,
                                         std::vector<Hash> log_topics = {}) {
    // Create the transaction.
    TransactionView transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.from = AddressFromInt(1);
    transaction.to = AddressFromInt(2);
    transaction.execution_gas_limit = 21000;
    transaction.value = 10;
    transaction.gas_price_limit = versioned_parameters.base_execution_gas_price;
    // Set the unique nonce to make the transaction IDs unique.
    transaction.nonce = next_transaction_nonce++;

    // Create the transaction receipt.
    TransactionReceipt transaction_receipt;
    transaction_receipt.execution_gas_consumed = 5;
    transaction_receipt.status = TransactionStatus::SUCCESS;
    // Add the logs.
    transaction_receipt.logs.resize(MallocDynamicSlabAllocator(), log_topics.size());
    for (std::size_t i = 0; i < log_topics.size(); i++) {
      TransactionLog& transaction_log = transaction_receipt.logs[i];
      transaction_log.address = transaction.to;
      transaction_log.topics.resize(MallocDynamicSlabAllocator(), 1);
      transaction_log.topics[0] = log_topics[i];
    }

    // Create an empty recording.
    WorldStateRecording recording;

    // Encode the transaction bundle.
    ecdsa::PrivateKey private_keys = ecdsa::GenerateNonRandomPrivateKey(1);
    std::vector<std::uint8_t> encoded_transaction_bundle;
    TransactionBundleEncoder::EncodeAndSignSingleTransaction(
        chain_parameters, transaction, private_keys, encoded_transaction_bundle);

    // Calculate the transaction ID.
    TransactionId transaction_id =
        TransactionBundleDecoder::GetSingleTransactionId(encoded_transaction_bundle);

    // And notify the history writer.
    history_writer.TransactionBundleExecuted(
        consensus_block.block_number, encoded_transaction_bundle, {&transaction, 1},
        {&transaction_id, 1}, {&recording, 1}, {&transaction_receipt, 1});

    return transaction_id;
  }
};

MATCHER_P(IsConsensusBlock, consensus_block, "") {
  return arg.consensus_block == consensus_block;
}

MATCHER_P(IsTransaction, transaction_id, "") {
  return arg.transaction_id == transaction_id;
}

TEST_F(HistoryTest, BlockWithSingleTransaction) {
  // Write a block containing a single transaction bundle.
  ConsensusBlock consensus_block;
  consensus_block.block_number = 1;
  history_writer.LedgerBlockStarted(consensus_block);
  TransactionId transaction_id = ExecuteSingleTransaction(consensus_block);
  history_writer.LedgerBlockFinished(consensus_block, 10, std::nullopt, Somi(1), std::nullopt, {},
                                     {});
  CollectSubscriberMessages();

  // Block number 1 must have been broadcast to the state subscriber.
  ASSERT_THAT(finished_blocks, ElementsAre(IsConsensusBlock(consensus_block)));

  // The transaction must also have been broadcast.
  ASSERT_THAT(finished_transactions, ElementsAre(IsTransaction(transaction_id)));

  // Then try and read the block at block number 1.
  Result<HistoricalLedgerBlock> historical_block = history_reader.LoadLedgerBlockFromNumber(1);
  ASSERT_TRUE(historical_block);
  ASSERT_EQ(historical_block->ledger_block.consensus_block, consensus_block);

  // This block must have the correct parent ledger block hash.
  ASSERT_EQ(historical_block->ledger_block.parent_ledger_block_hash,
            starting_ledger_block.ledger_block_hash);

  // And try and read the block by its hash.
  ASSERT_EQ(smash::SerialiseToVector(EXPECT(history_reader.LoadLedgerBlockFromHash(
                historical_block->ledger_block.ledger_block_hash))),
            smash::SerialiseToVector(*historical_block));

  // Then try and read the transaction by its transaction ID.
  {
    LedgerBlock block;
    HistoricalTransactionBundle transaction_bundle;
    TransactionView transaction;
    HistoricalTransactionReceipt transaction_receipt;
    ASSERT_TRUE(history_reader.LoadTransaction(transaction_id, block, transaction_bundle,
                                               transaction, transaction_receipt));
    ASSERT_EQ(transaction.execution_gas_limit, 21000);
    ASSERT_EQ(transaction_receipt.transaction_sender, AddressFromInt(1));
    ASSERT_EQ(transaction_receipt.transaction_receipt.execution_gas_consumed, 5);
    ASSERT_EQ(transaction_receipt.paid_transaction_index_in_block, 0);
    ASSERT_EQ(transaction_receipt.first_log_index_in_block, 0);
  }
}

TEST_F(HistoryTest, MultipleBlocks) {
  // Write 10 blocks containing a single transaction bundle each.
  std::vector<ConsensusBlock> consensus_blocks;
  std::vector<TransactionId> transactions;
  for (LedgerBlockNumber block_number = 1; block_number <= 10; block_number++) {
    ConsensusBlock& consensus_block = consensus_blocks.emplace_back();
    consensus_block.block_number = block_number;
    history_writer.LedgerBlockStarted(consensus_block);
    transactions.emplace_back(ExecuteSingleTransaction(consensus_block));
    history_writer.LedgerBlockFinished(consensus_block, 10, std::nullopt, Somi(1), std::nullopt, {},
                                       {});
  }
  CollectSubscriberMessages();

  // All blocks must have been broadcast to the state subscriber, in order.
  ASSERT_EQ(finished_blocks.size(), 10);
  for (LedgerBlockNumber block_number = 1; block_number <= 10; block_number++) {
    ASSERT_EQ(finished_blocks[block_number - 1].consensus_block,
              consensus_blocks[block_number - 1]);
  }

  // All transaction must also have been broadcast.
  ASSERT_EQ(finished_transactions.size(), 10);
  for (LedgerBlockNumber block_number = 1; block_number <= 10; block_number++) {
    ASSERT_EQ(finished_transactions[block_number - 1].transaction_id,
              transactions[block_number - 1]);
  }

  // Then try and read each block by its number.
  for (LedgerBlockNumber block_number = 1; block_number <= 10; block_number++) {
    Result<HistoricalLedgerBlock> historical_block =
        history_reader.LoadLedgerBlockFromNumber(block_number);
    ASSERT_TRUE(historical_block);
    ASSERT_EQ(historical_block->ledger_block.consensus_block, consensus_blocks[block_number - 1]);
  }

  // Then iterate through all blocks in a range and make they are correct.
  std::vector<HistoricalLedgerBlock> iterated_blocks;
  EXPECT(history_reader.ForEachBlockInRange(
      3, 8, [&](const HistoricalLedgerBlock& block) { iterated_blocks.emplace_back(block); }));
  ASSERT_EQ(iterated_blocks.size(), 5);
  for (LedgerBlockNumber block_number = 3; block_number < 8; block_number++) {
    ASSERT_EQ(iterated_blocks[block_number - 3].ledger_block.consensus_block,
              consensus_blocks[block_number - 1]);
  }

  // Then try and read each transaction by its transaction ID.
  for (TransactionId transaction_id : transactions) {
    LedgerBlock block;
    HistoricalTransactionBundle transaction_bundle;
    TransactionView transaction;
    HistoricalTransactionReceipt transaction_receipt;
    ASSERT_TRUE(history_reader.LoadTransaction(transaction_id, block, transaction_bundle,
                                               transaction, transaction_receipt));
    ASSERT_EQ(transaction.execution_gas_limit, 21000);
    ASSERT_EQ(transaction_receipt.transaction_sender, AddressFromInt(1));
    ASSERT_EQ(transaction_receipt.transaction_receipt.execution_gas_consumed, 5);
    ASSERT_EQ(transaction_receipt.paid_transaction_index_in_block, 0);
    ASSERT_EQ(transaction_receipt.first_log_index_in_block, 0);
  }
}

TEST_F(HistoryTest, LogIteration) {
  // Write 500 blocks, each containing 10 transactions, each containing a log. This many blocks is
  // enough to cause multiple log bloom filters.
  std::vector<TransactionId> transactions;
  // Choose a topic hash we will later filter for, and one we won't.
  Hash matching_log_topic = HashFromInt(100);
  Hash non_matching_log_topic = HashFromInt(101);
  std::vector<TransactionId> transactions_which_should_match;
  for (LedgerBlockNumber block_number = 1; block_number <= 500; block_number++) {
    ConsensusBlock consensus_block;
    consensus_block.block_number = block_number;
    history_writer.LedgerBlockStarted(consensus_block);
    for (std::size_t transaction_index = 0; transaction_index < 10; transaction_index++) {
      // Pick a topic for this log. We match the 5th transaction on every 3rd block.
      bool should_match = transaction_index == 4 && (block_number % 3 == 0);
      Hash log_topic = should_match ? matching_log_topic : non_matching_log_topic;

      // And add a transaction containing this log topic.
      transactions.emplace_back(ExecuteSingleTransaction(consensus_block, {log_topic}));
      if (should_match) {
        transactions_which_should_match.emplace_back(transactions.back());
      }
    }
    history_writer.LedgerBlockFinished(consensus_block, 10, HashFromInt(block_number), Somi(1),
                                       std::nullopt, {}, {});
  }
  CollectSubscriberMessages();

  // The log subscription should have received all logs.
  ASSERT_EQ(finished_logs.size(), transactions.size());
  for (std::size_t i = 0; i < transactions.size(); i++) {
    ASSERT_EQ(transactions[i], finished_logs[i].transaction_id);
  }

  // Then build a log filter containing the matching topic.
  LogFilter log_filter;
  log_filter.topic_selectors.emplace_back().emplace();
  log_filter.topic_selectors[0]->emplace_back(matching_log_topic);

  // Then iterate through the logs that match this filter.
  std::vector<TransactionId> found_transaction_ids;
  EXPECT(history_reader.ForEachLogInBlockRange(
      0, 500, log_filter,
      [&](const HistoricalLedgerBlock& block, const HistoricalTransactionBundle& bundle,
          const TransactionId& transaction_id, const TransactionView& transaction,
          const HistoricalTransactionReceipt& transaction_receipt,
          std::size_t log_index) { found_transaction_ids.emplace_back(transaction_id); }));

  // We should have found the matching transactions.
  ASSERT_EQ(transactions_which_should_match, found_transaction_ids);
}

TEST_F(HistoryTest, HistoricalReader) {
  // Add some accounts to the world state.
  for (std::size_t i = 0; i < 10; i++) {
    Address address = AddressFromInt(i);
    EXPECT(world_state_modifier.CreateAccount(address))->account_transaction_nonce = i;
  }

  // Take a snapshot.
  Hash state_snapshot = world_state.TakeSnapshot(storage_database);

  // Then write some historical blocks into the storage database, including some post-state which
  // will change the values of some accounts, and setting each block to use the snapshot we just
  // took.
  for (LedgerBlockNumber block_number = 1; block_number < 10; block_number++) {
    HistoricalLedgerBlock block;
    block.ledger_block.consensus_block.block_number = block_number;
    block.ledger_block.execution_block.state_snapshot_block_number = 0;
    block.ledger_block.execution_block.execution_state_snapshot = state_snapshot;
    block.block_writes.GetAssumingValid().emplace();
    ExecutionAccountState new_account_state;
    new_account_state.account_transaction_nonce = 1000 + block_number;
    block.block_writes.GetAssumingValid()->account_state.writes.emplace_back(
        AddressFromInt(block_number), new_account_state);
    storage_database.SetSmashData(
        StorageKey::KeyFromHash(StorageKeyType::HISTORICAL_BLOCKS, HashFromInt(block_number)),
        block);
    storage_database.SetSmashData(
        StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER, block_number),
        HashFromInt(block_number));
  }

  // Set the latest ledger block to be just passed these.
  storage_database.SetSmashData<LedgerBlockNumber>(
      StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER), 11);

  // Then create a historical state request for each block, and expect the correct state to be read.
  std::atomic<std::size_t> num_requests_remaining = 0;
  for (LedgerBlockNumber block_number = 1; block_number < 10; block_number++) {
    num_requests_remaining++;
    historical_state_executor.EnqueueHistoricalStateRequest(
        block_number,
        [block_number,
         &num_requests_remaining](Result<WorldStateHistoricalReader&> historical_reader) {
          num_requests_remaining--;
          ASSERT_TRUE(historical_reader);
          for (std::size_t i = 0; i < 10; i++) {
            Optional<ExecutionAccountState> account_state =
                EXPECT(historical_reader->account_state.GetValue(AddressFromInt(i)));
            ASSERT_TRUE(account_state);
            if (i >= 1 && i <= block_number) {
              ASSERT_EQ(account_state->account_transaction_nonce, 1000 + i);
            } else {
              ASSERT_EQ(account_state->account_transaction_nonce, i);
            }
          }
        });
  }

  // Loop until all requests are finished, as they are made asynchrously.
  while (num_requests_remaining > 0) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}

TEST_F(HistoryTest, ChainStatistics) {
  // Write 10 epochs of blocks containing a single added account in each block.
  std::size_t total_num_blocks = 10 * chain_parameters.protocol_parameters.ledger_blocks_per_epoch;
  for (LedgerBlockNumber block_number = 1; block_number < total_num_blocks; block_number++) {
    std::size_t index_in_epoch =
        chain_parameters.protocol_parameters.GetBlockIndexInEpoch(block_number);
    ChainStatistics cumulative_epoch_statistics;
    cumulative_epoch_statistics.num_accounts_added = index_in_epoch + 1;
    ConsensusBlock consensus_block;
    consensus_block.block_number = block_number;
    history_writer.LedgerBlockStarted(consensus_block);
    history_writer.LedgerBlockFinished(consensus_block, 10, ZeroHash(), Somi(1), std::nullopt,
                                       cumulative_epoch_statistics, {});
  }

  // Then randomly get chain statistic from block ranges.
  for (std::size_t i = 0; i < 10000; i++) {
    LedgerBlockNumber from = NonRandomInteger<LedgerBlockNumber>(i, 10, total_num_blocks - 1);
    LedgerBlockNumber to =
        NonRandomInteger<LedgerBlockNumber>((1ull << 30) + i, from, total_num_blocks - 1);
    RELEASE_ASSERT(to >= from);
    ChainStatistics statistics = EXPECT(history_reader.GetChainStatisticsBetweenBlocks(from, to));
    ASSERT_EQ(statistics.num_accounts_added, 1 + to - from);
  }
}
