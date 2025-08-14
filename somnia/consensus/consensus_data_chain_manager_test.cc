#include "somnia/consensus/consensus_data_chain_manager.h"

#include "somnia/crypto/bls.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

struct ConsensusDataChainManagerTest : ::testing::Test {
  static constexpr std::uint64_t kMaximumValidationGasPerConsensusBlock = 100000000000;

  ChainParameters chain_parameters = [&] {
    ChainParameters parameters;
    parameters.protocol_parameters.maximum_validation_gas_per_consensus_block =
        kMaximumValidationGasPerConsensusBlock;
    return parameters;
  }();
  TestUserSet validator_set = TestUserSet::CreateNonRandomUserSet(0, 4);
  EpochManager epoch_manager = [&]() {
    EpochManager manager{chain_parameters};
    manager.SetEpoch(0, validator_set.GetNodes());
    return manager;
  }();
  ConsensusDataChainManager consensus_data_chain_manager{chain_parameters, epoch_manager};
  EpochData epoch_data = epoch_manager.GetEpoch(0);

  ConsensusDataChainManagerTest() {
    consensus_data_chain_manager.EpochStarted(0);
  }

  QuorumSignature CreateQuorumSignature(Hash message_hash) {
    std::vector<PartialSignature> signatures;

    // Add signatures till we reach the required vote threshold.
    std::uint64_t num_votes = 0;
    for (std::size_t i = 0; num_votes < kTwoFPlusOneVotes; i++) {
      RELEASE_ASSERT(i < epoch_data.GetCommitteeSize());
      PartialSignature signature;
      signature.signer = epoch_data.GetValidator(i).address;
      signature.signature = bls::pop::CreateSignature(
          message_hash,
          validator_set[epoch_data.GetValidator(i).address].private_keys->GetBLSPrivateKey());
      signatures.emplace_back(signature);
      num_votes += epoch_data.GetNumVotes(i);
    }

    return QuorumSignature::CreateQuorumSignature(epoch_data, signatures);
  }
};

TEST_F(ConsensusDataChainManagerTest, AdvanceDataChain) {
  // Create a data chain owned by the first validator.
  Address data_chain_owner = epoch_data.GetAddressForReplica(0);
  DataChainId data_chain_id;
  data_chain_id.data_chain_owner = data_chain_owner;
  data_chain_id.data_chain_epoch_number = 0;

  // Extend the data chain to height 4.
  {
    // Create a head commitment to block number 4.
    DataChain::HeadCommitment head_commitment;
    head_commitment.data_chain_id = data_chain_id;
    head_commitment.data_chain_height = 4;
    for (std::size_t i = 0; i < 4; i++) {
      DataChain::HeadCommitment::HeadBlock block;
      block.block_hash = HashFromInt(i);
      block.data_chain_block_resources = {1, 1, 1};
      block.total_resources_committed = FrontendResources{1 + i, 1 + i, 1 + i};
      head_commitment.head_blocks.emplace_back(block);
    }

    // Create a signed advance transaction to this head commitment.
    AdvanceDataChainTransaction advance_transaction;
    advance_transaction.head_commitment = head_commitment;
    advance_transaction.quorum_signature =
        CreateQuorumSignature(advance_transaction.head_commitment.GetMessageHash());

    // And apply this transaction.
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_BE_EXECUTED);
    consensus_data_chain_manager.ExecuteTransaction(advance_transaction);
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED);
  }

  // Collect the consensus block.
  {
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    consensus_data_chain_manager.FillDataChainBlocksInNextBlock(consensus_block);
    ASSERT_EQ(consensus_block.data_chain_blocks.size(), 4);
    for (std::size_t i = 0; i < 4; i++) {
      ASSERT_EQ(consensus_block.data_chain_blocks[i], HashFromInt(i));
    }
  }

  // Collect another consensus block, which should be empty.
  {
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    consensus_data_chain_manager.FillDataChainBlocksInNextBlock(consensus_block);
    ASSERT_EQ(consensus_block.data_chain_blocks.size(), 0);
  }

  // Now extend it again to height 8.
  {
    // Create a head commitment to block number 8.
    DataChain::HeadCommitment head_commitment;
    head_commitment.data_chain_id = data_chain_id;
    head_commitment.data_chain_height = 8;
    for (std::size_t i = 0; i < 4; i++) {
      DataChain::HeadCommitment::HeadBlock block;
      block.block_hash = HashFromInt(4 + i);
      block.data_chain_block_resources = {1, 1, 1};
      block.total_resources_committed = FrontendResources{5 + i, 5 + i, 5 + i};
      head_commitment.head_blocks.emplace_back(block);
    }

    // Create a signed advance transaction to this head commitment.
    AdvanceDataChainTransaction advance_transaction;
    advance_transaction.head_commitment = head_commitment;
    advance_transaction.quorum_signature =
        CreateQuorumSignature(advance_transaction.head_commitment.GetMessageHash());

    // And apply this transaction.
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_BE_EXECUTED);
    consensus_data_chain_manager.ExecuteTransaction(advance_transaction);
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED);
  }

  // Collect the consensus block.
  {
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    consensus_data_chain_manager.FillDataChainBlocksInNextBlock(consensus_block);
    ASSERT_EQ(consensus_block.data_chain_blocks.size(), 4);
    for (std::size_t i = 0; i < 4; i++) {
      ASSERT_EQ(consensus_block.data_chain_blocks[i], HashFromInt(4 + i));
    }
  }
}

TEST_F(ConsensusDataChainManagerTest, InvalidAdvanceDataChain) {
  // Create a data chain owned by the first validator.
  Address data_chain_owner = epoch_data.GetAddressForReplica(0);
  DataChainId data_chain_id;
  data_chain_id.data_chain_owner = data_chain_owner;
  data_chain_id.data_chain_epoch_number = 0;

  // Extend the data chain to height 4.
  {
    // Create a head commitment to block number 4.
    DataChain::HeadCommitment head_commitment;
    head_commitment.data_chain_id = data_chain_id;
    head_commitment.data_chain_height = 4;
    for (std::size_t i = 0; i < 4; i++) {
      DataChain::HeadCommitment::HeadBlock block;
      block.block_hash = HashFromInt(i);
      block.data_chain_block_resources = {1, 1, 1};
      block.total_resources_committed = FrontendResources{1 + i, 1 + i, 1 + i};
      head_commitment.head_blocks.emplace_back(block);
    }

    // Create a signed advance transaction to this head commitment.
    AdvanceDataChainTransaction advance_transaction;
    advance_transaction.head_commitment = head_commitment;
    advance_transaction.quorum_signature =
        CreateQuorumSignature(advance_transaction.head_commitment.GetMessageHash());

    // And apply this transaction.
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_BE_EXECUTED);
    consensus_data_chain_manager.ExecuteTransaction(advance_transaction);
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED);
  }

  // Collect the consensus block.
  {
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    consensus_data_chain_manager.FillDataChainBlocksInNextBlock(consensus_block);
    ASSERT_EQ(consensus_block.data_chain_blocks.size(), 4);
    for (std::size_t i = 0; i < 4; i++) {
      ASSERT_EQ(consensus_block.data_chain_blocks[i], HashFromInt(i));
    }
  }

  // Now try and extend it to height 2.
  {
    // Create a head commitment to block number 2.
    DataChain::HeadCommitment head_commitment;
    head_commitment.data_chain_id = data_chain_id;
    head_commitment.data_chain_height = 2;
    for (std::size_t i = 0; i < 2; i++) {
      DataChain::HeadCommitment::HeadBlock block;
      block.block_hash = HashFromInt(i);
      block.data_chain_block_resources = {1, 1, 1};
      block.total_resources_committed = FrontendResources{1 + i, 1 + i, 1 + i};
      head_commitment.head_blocks.emplace_back(block);
    }

    // Create a signed advance transaction to this head commitment.
    AdvanceDataChainTransaction advance_transaction;
    advance_transaction.head_commitment = head_commitment;
    advance_transaction.quorum_signature =
        CreateQuorumSignature(advance_transaction.head_commitment.GetMessageHash());

    // This transaction should not be executable.
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED);
  }
}

TEST_F(ConsensusDataChainManagerTest, OverValidationGasLimit) {
  // Create a data chain owned by the first validator.
  Address data_chain_owner = epoch_data.GetAddressForReplica(0);
  DataChainId data_chain_id;
  data_chain_id.data_chain_owner = data_chain_owner;
  data_chain_id.data_chain_epoch_number = 0;

  // Extend the data chain to height 2, with each block being just under the validation block limit
  // (and nowhere near the execution block limit).
  {
    DataChain::HeadCommitment head_commitment;
    head_commitment.data_chain_id = data_chain_id;
    head_commitment.data_chain_height = 2;
    FrontendResources resources_so_far = {};
    for (std::size_t i = 0; i < 2; i++) {
      DataChain::HeadCommitment::HeadBlock block;
      block.block_hash = HashFromInt(i);
      block.data_chain_block_resources.validation_gas =
          kMaximumValidationGasPerConsensusBlock - 100;
      resources_so_far += block.data_chain_block_resources;
      block.total_resources_committed = resources_so_far;
      head_commitment.head_blocks.emplace_back(block);
    }

    // Create a signed advance transaction to this head commitment.
    AdvanceDataChainTransaction advance_transaction;
    advance_transaction.head_commitment = head_commitment;
    advance_transaction.quorum_signature =
        CreateQuorumSignature(advance_transaction.head_commitment.GetMessageHash());

    // And apply this transaction.
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_BE_EXECUTED);
    consensus_data_chain_manager.ExecuteTransaction(advance_transaction);
    ASSERT_EQ(consensus_data_chain_manager.GetTransactionExecutionStatus(advance_transaction),
              pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED);
  }

  // Collect the first consensus block, which should only contain the first data chain block.
  {
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    consensus_data_chain_manager.FillDataChainBlocksInNextBlock(consensus_block);
    ASSERT_EQ(consensus_block.data_chain_blocks.size(), 1);
    ASSERT_EQ(consensus_block.data_chain_blocks[0], HashFromInt(0));
  }

  // Collect the second consensus block, which should contain the second data chain block.
  {
    ConsensusBlock consensus_block;
    consensus_block.block_number = 0;
    consensus_data_chain_manager.FillDataChainBlocksInNextBlock(consensus_block);
    ASSERT_EQ(consensus_block.data_chain_blocks.size(), 1);
    ASSERT_EQ(consensus_block.data_chain_blocks[0], HashFromInt(1));
  }
}
