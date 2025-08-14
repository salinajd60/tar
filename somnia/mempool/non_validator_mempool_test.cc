
#include "non_validator_mempool.h"

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/lib/logging.h"
#include "somnia/protocol/protocol_outgoing_router.h"
#include "somnia/state/gas_price_oracle.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include "somnia/transport/peer_network.h"
#include "validator_mempool.h"

#include <gtest/gtest.h>

using namespace somnia;
using namespace somnia::mempool;

// Implement the serialiser for MempoolMessage to just serialise it directly.
template <>
void ProtocolMessageSerialiser<MempoolMessage>::EncodeProtocolMessage(
    smash::SmashEncoder& encoder, const MempoolMessage& message) {
  encoder.Write(message);
}

struct NonValidatorMempoolTest : ::testing::Test {
  VersionedProtocolParameters versioned_parameters;
  ChainParameters chain_parameters;
  TestUserSet validator_set = TestUserSet::CreateNonRandomUserSet(1, 4);
  TestUserSet test_user_set = TestUserSet::CreateNonRandomUserSet(1, 10);
  WorldState world_state{chain_parameters};
  WorldStateModifier world_state_modifier{world_state};
  Address our_address = NonRandomAddress(10000);
  EpochData epoch_data{0, validator_set.GetNodes()};
  MockedPeerNetworkTransport peer_network_transport;
  MempoolCallbackProcessor callback_processor;
  NonValidatorMempool non_validator_mempool{chain_parameters, our_address, peer_network_transport,
                                            world_state, callback_processor};
  UnorderedMap<std::vector<std::uint8_t>, MempoolResult<void>> submission_results;
  LedgerBlockNumber next_ledger_block_to_execute = 0;

  NonValidatorMempoolTest() {
    // Create the singleton state.
    SingletonKey singleton_key;
    EXPECT(world_state_modifier.singleton_state.CreateValue(singleton_key));

    // And start the epoch.
    non_validator_mempool.OnEpochStarted(ProposerThread{}, epoch_data);

    // And connect all of the validators to this peer.
    for (const auto& validator : validator_set) {
      peer_network_transport.all_connected_peers.emplace(validator.address);
    }

    // And execute one block in order to fill in the connected validators in the mempool.
    ExecuteNextBlock();
  }

  void SetAccountBalance(std::uint64_t account_index, uint256 balance) {
    TestBalanceManager::SetBalance(*EXPECT(world_state_modifier.GetOrCreateAccountHandleView(
                                       test_user_set[account_index].address)),
                                   balance);
  }

  void SetAccountNonce(std::uint64_t account_index, std::uint64_t nonce) {
    EXPECT(world_state_modifier.GetOrCreateAccountHandleView(test_user_set[account_index].address))
        ->account_transaction_nonce = nonce;
  }

  void ExecuteNextBlock() {
    for (std::size_t i = 0; i < chain_parameters.local_parameters.num_validation_workers; i++) {
      non_validator_mempool.TickValidatorShard(ValidationThread{}, i);
    }
    non_validator_mempool.LedgerBlockExecuted(ExecutionThread{}, next_ledger_block_to_execute++);
    non_validator_mempool.TickExecutionCore(ExecutionThread{}, world_state);
    non_validator_mempool.TickProposerThread(ProposerThread{});
    callback_processor.ProcessCallbacks(ProposerThread{});
  }

  std::uint64_t GetTargetValidatorIndex(std::uint64_t sender_index, std::uint64_t retry_count) {
    MempoolTransaction transaction;
    transaction.transaction.emplace();
    transaction.transaction->from = test_user_set[sender_index].address;
    return (non_validator_mempool.GetFirstValidatorIndexForTransaction(transaction) + retry_count) %
        epoch_data.GetCommitteeSize();
  }

  MempoolTransaction CreateTransaction(std::uint64_t sender_index, std::uint64_t nonce,
                                       uint256 required_cost) {
    // Create the transaction.
    TransactionView transaction;
    transaction.transaction_type = TransactionType::STANDARD_TRANSACTION;
    transaction.from = test_user_set[sender_index].address;
    transaction.to = ZeroAddress();
    transaction.nonce = nonce;
    transaction.execution_gas_limit = transaction.GetBaseExecutionGasFee(
        chain_parameters, chain_parameters.protocol_parameters.GetLatestVersionedParameters());
    uint256 execution_gas_price = GasPriceOracle::GetGasPrice({}, versioned_parameters);
    RELEASE_ASSERT(required_cost >= execution_gas_price * transaction.execution_gas_limit);
    transaction.value = required_cost - (execution_gas_price * transaction.execution_gas_limit);
    transaction.gas_price_limit = execution_gas_price;

    // Encode and sign the transaction.
    MempoolTransaction mempool_transaction;
    TransactionBundleEncoder::EncodeAndSignSingleTransaction(
        chain_parameters, transaction,
        test_user_set[sender_index].private_keys->GetECDSAPrivateKey(),
        mempool_transaction.encoded_transaction_data);

    // Add the submission callback.
    mempool_transaction.submission_callback =
        [this, transaction = mempool_transaction.encoded_transaction_data](
            auto, MempoolResult<void> result) { submission_results[transaction] = result; };

    return mempool_transaction;
  }

  struct SentMessage {
    std::uint64_t validator_index = 0;
    MempoolMessage message;
  };
  std::vector<SentMessage> FlushSentMessages() {
    // Collect the sent messages.
    std::vector<SentMessage> sent_messages;
    for (const auto& [peer_address, messages] : peer_network_transport.messages_sent_to_each_peer) {
      for (const auto& packet : messages) {
        smash::SmashDecoder decoder{packet};
        while (decoder.BytesRemaining() > 0) {
          MempoolMessage message;
          RELEASE_ASSERT(decoder.TryRead(message));
          sent_messages.emplace_back(
              SentMessage{epoch_data.GetReplicaIndex(peer_address), message});
        }
      }
    }
    peer_network_transport.messages_sent_to_each_peer.clear();

    // And then stable sort by validator index.
    std::stable_sort(sent_messages.begin(), sent_messages.end(), [](const auto& a, const auto& b) {
      return a.validator_index < b.validator_index;
    });
    return sent_messages;
  }
};

TEST_F(NonValidatorMempoolTest, NonValidator) {
  // Create the account.
  SetAccountBalance(0, Somi(100));

  // Add two transactions from the same users and incrementing nonces.
  auto first_transaction = CreateTransaction(0, 0, Somi(1));
  auto second_transaction = CreateTransaction(0, 1, Somi(1));
  non_validator_mempool.AddTransaction(AnyThread{}, first_transaction);
  non_validator_mempool.AddTransaction(AnyThread{}, second_transaction);

  // Execute the next block.
  ExecuteNextBlock();

  // The transaction submission callbacks should have been fired with a successful result.
  ASSERT_EQ(submission_results.size(), 2);
  ASSERT_EQ(submission_results.at(first_transaction.encoded_transaction_data),
            MempoolResult<void>());
  ASSERT_EQ(submission_results.at(second_transaction.encoded_transaction_data),
            MempoolResult<void>());

  // The transactions should have been sent to the first validator (as its pinned by sender
  // account).
  auto sent_messages = FlushSentMessages();
  ASSERT_EQ(sent_messages.size(), 2);
  ASSERT_EQ(sent_messages[0].validator_index, GetTargetValidatorIndex(0, 0));
  ASSERT_EQ(std::get<SendMempoolTransactionRequestMessage>(sent_messages[0].message)
                .encoded_transaction_data,
            first_transaction.encoded_transaction_data);
  ASSERT_EQ(sent_messages[1].validator_index, GetTargetValidatorIndex(0, 0));
  ASSERT_EQ(std::get<SendMempoolTransactionRequestMessage>(sent_messages[1].message)
                .encoded_transaction_data,
            second_transaction.encoded_transaction_data);
}

TEST_F(NonValidatorMempoolTest, NonceInFuture) {
  // Create the account.
  SetAccountBalance(0, Somi(100));

  // Try and add a transaction with the wrong nonce.
  auto transaction = CreateTransaction(0, 5, Somi(1));
  non_validator_mempool.AddTransaction(AnyThread{}, transaction);

  // Execute the next block.
  ExecuteNextBlock();

  // The transaction submission callback should still succeed, as the transaction can be executed at
  // some point in the future.
  ASSERT_EQ(submission_results.size(), 1);
  ASSERT_TRUE(submission_results.at(transaction.encoded_transaction_data).is_ok());

  // The transaction should have been sent to the first validator, as it can be executable in the
  // future.
  auto sent_messages = FlushSentMessages();
  ASSERT_EQ(sent_messages.size(), 1);
  ASSERT_EQ(sent_messages[0].validator_index, GetTargetValidatorIndex(0, 0));
  ASSERT_EQ(std::get<SendMempoolTransactionRequestMessage>(sent_messages[0].message)
                .encoded_transaction_data,
            transaction.encoded_transaction_data);

  // Leave the transaction as unexecuted, and run enough blocks to retry the transaction.
  for (std::size_t i = 0; i < 32; i++) {
    ExecuteNextBlock();
  }

  // The transaction should not have been sent to the next validator, as it is still not executable.
  ASSERT_EQ(FlushSentMessages().size(), 0);

  // Then change the account nonce, making this transaction executable.
  SetAccountNonce(0, 5);

  // And run enough blocks to retry the transaction.
  for (std::size_t i = 0; i < 32; i++) {
    ExecuteNextBlock();
  }

  // This should now have sent the transaction to the second validator.
  sent_messages = FlushSentMessages();
  ASSERT_EQ(sent_messages.size(), 1);
  ASSERT_EQ(sent_messages[0].validator_index, GetTargetValidatorIndex(0, 1));
  ASSERT_EQ(std::get<SendMempoolTransactionRequestMessage>(sent_messages[0].message)
                .encoded_transaction_data,
            transaction.encoded_transaction_data);
}
