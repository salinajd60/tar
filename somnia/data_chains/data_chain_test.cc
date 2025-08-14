#include "somnia/data_chains/data_chain.h"
#include "somnia/node/protocol_network.h"
#include "somnia/test/common.h"
#include "somnia/test/test_user.h"
#include "spdlog/sinks/ostream_sink.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

struct DataChainTest : ::testing::Test {
  ChainParameters chain_parameters;
  StorageDatabase storage_database{NewTestWorkDir("data_chains"), {}};
  TestUserSet validator_set = TestUserSet::CreateNonRandomUserSet(0, 4);
  TestUser our_user = validator_set[0];
  TestUser data_chain_owner_user = validator_set[1];
  MockedPeerNetworkTransport peer_network_transport;
  ProtocolOutgoingRouter protocol_outgoing_router{our_user.address, peer_network_transport};
  EpochManager epoch_manager = [&]() {
    EpochManager manager{chain_parameters};
    manager.SetEpoch(0, validator_set.GetNodes());
    return manager;
  }();
  DataChainId data_chain_id{data_chain_owner_user.address, 0};
  DataChain data_chain{chain_parameters, storage_database, protocol_outgoing_router,
                       epoch_manager,    data_chain_id,    *our_user.private_keys};

  DataChainTest() {
    // Connect all peers in the epoch.
    for (const auto& peer : epoch_manager.GetEpoch(0).committee_node_addresses) {
      peer_network_transport.all_connected_peers.insert(peer);
    }
    protocol_outgoing_router.FlushMessages();
  }

  DataChain::BlockView GetBlock(const Hash& block_hash) {
    return storage_database.GetSmashDataChecked<DataChain::BlockView>(
        StorageKey::KeyFromHash(StorageKeyType::DATA_CHAIN_BLOCK, block_hash));
  }

  // This is the block which can be passed into `CreateDataChainBlock` in order to create the first
  // data chain block.
  DataChain::BlockView ZeroBlock() {
    DataChain::BlockView block;
    block.block_hash = ZeroHash();
    block.total_resources_committed = {};
    return block;
  }

  DataChain::BlockView CreateDataChainBlock(std::uint64_t block_number,
                                            const DataChain::BlockView& parent_block,
                                            const std::string& data,
                                            std::uint64_t uncompressed_size = 10000) {
    // Create the block.
    DataChain::BlockView block;
    block.data_chain_id = data_chain_id;
    block.block_number = block_number;
    block.parent_hash = parent_block.block_hash;
    block.data = storage.emplace_back(StringToBytes(data));
    block.data_chain_block_resources = {10000, 10000, uncompressed_size};
    block.total_resources_committed =
        parent_block.total_resources_committed + block.data_chain_block_resources;
    block.block_hash = block.CalculateHash();
    block.signature = ecdsa::CreateSignature(
        block.block_hash, data_chain_owner_user.private_keys->GetECDSAPrivateKey());
    return block;
  }

  struct BlockRequest {
    DataChainId data_chain_id;
    DataChainBlockNumber block_number;
    std::vector<Address> requested_peers;
  };

  std::vector<BlockRequest> CollectBlockRequests() {
    // Collect the block requests that were sent to the protocol.
    protocol_outgoing_router.FlushMessages();

    // Then deserialise the requests sent to any peer.
    std::vector<BlockRequest> requests;
    for (auto& [other_peer, messages] : peer_network_transport.messages_sent_to_each_peer) {
      for (const auto& message : messages) {
        // These must be protocol packets containing block requsts or head commitments.
        smash::SmashDecoder packet_reader{message};
        ProtocolMessage protocol_message;
        while (packet_reader.TryRead(protocol_message)) {
          Match(
              protocol_message,
              [&](const DataChain::DataChainBlockRequest& request) {
                // See if we already have this exact block request.
                Optional<BlockRequest&> matched_block_request;
                for (auto& block_request : requests) {
                  if (block_request.block_number == request.block_number &&
                      block_request.data_chain_id == request.data_chain_id) {
                    matched_block_request = block_request;
                    break;
                  }
                }

                if (!matched_block_request) {
                  // This is a new block request.
                  matched_block_request = requests.emplace_back(
                      BlockRequest{request.data_chain_id, request.block_number});
                }

                // Add the fact that this was requested from this peer.
                matched_block_request->requested_peers.emplace_back(other_peer);
              },
              [](const DataChain::ProofOfHeadCommitment&) {
                // We just drop head commitments.
              },
              [](const auto&) {
                // Nothing else should have been sent.
                RELEASE_ASSERT(false);
              });
        }
      }
      messages.clear();
    }

    // And sort them.
    std::sort(requests.begin(), requests.end(),
              [](const auto& a, const auto& b) { return a.block_number < b.block_number; });

    return requests;
  }

private:
  std::vector<std::vector<std::uint8_t>> storage;
};

TEST_F(DataChainTest, AddDataChainBlock) {
  // Add a new block.
  DataChain::BlockView block_a = CreateDataChainBlock(0, ZeroBlock(), "payload");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_a);

  // This should now be committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 1);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(0), block_a.block_hash);

  // Add another block which extends this block.
  DataChain::BlockView block_b = CreateDataChainBlock(1, block_a, "payload2");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_b);

  // This should now be committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 2);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(1), block_b.block_hash);

  // We should still be respecting this chain.
  ASSERT_TRUE(data_chain.IsSigningHeadCommitments());
}

TEST_F(DataChainTest, AddDataChainBlockOutOfOrder) {
  // Create three data chain blocks.
  DataChain::BlockView block_a = CreateDataChainBlock(0, ZeroBlock(), "payload");
  DataChain::BlockView block_b = CreateDataChainBlock(1, block_a, "payload");
  DataChain::BlockView block_c = CreateDataChainBlock(2, block_b, "payload");

  // Add them in reverse order.
  data_chain.ReceivedBlock(block_c);
  data_chain.ReceivedBlock(block_b);
  data_chain.ReceivedBlock(block_a);

  // They should all be committed in the correct order.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 3);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(0), block_a.block_hash);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(1), block_b.block_hash);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(2), block_c.block_hash);

  // We should still be respecting this chain.
  ASSERT_TRUE(data_chain.IsSigningHeadCommitments());
}

TEST_F(DataChainTest, ConflictingBlock) {
  // Add a new block.
  DataChain::BlockView block_a = CreateDataChainBlock(0, ZeroBlock(), "payload");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_a);

  // This should now be committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 1);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(0), block_a.block_hash);

  // Add another block for the next block number.
  DataChain::BlockView block_b = CreateDataChainBlock(1, block_a, "payload");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_b);

  // This should now be committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 2);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(1), block_b.block_hash);

  // Add another block for the same block number, and the same payload.
  DataChain::BlockView block_c = CreateDataChainBlock(1, block_a, "payload");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_c);

  // This should have had no impact.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 2);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(1), block_b.block_hash);

  // And we should still be respecting this data chain.
  ASSERT_TRUE(data_chain.IsSigningHeadCommitments());

  // Add another block for the same block number, but with a different payload.
  DataChain::BlockView block_d = CreateDataChainBlock(1, block_a, "diff_payload");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_d);

  // This should not change the committed chain height.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 2);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(1), block_b.block_hash);

  // But we should now not be respecting this data chain.
  ASSERT_FALSE(data_chain.IsSigningHeadCommitments());
}

TEST_F(DataChainTest, AddInvalidParentBlock) {
  // Add a new block.
  DataChain::BlockView block_a = CreateDataChainBlock(0, ZeroBlock(), "payload");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_a);

  // This should now be committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 1);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(0), block_a.block_hash);

  // Add another block for the next block number, but with a different parent hash.
  DataChain::BlockView bad_parent_block = block_a;
  bad_parent_block.block_hash = NonRandomHash(0);
  DataChain::BlockView block_b = CreateDataChainBlock(1, bad_parent_block, "payload2");

  // And add this to the data chain. This is a valid block so should be received (despite it not
  // extending the committed chain).
  data_chain.ReceivedBlock(block_b);

  // This should not have been committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 1);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(0), block_a.block_hash);

  // We should no longer be respecting this chain.
  ASSERT_FALSE(data_chain.IsSigningHeadCommitments());

  // Add another block for the same block number, but now with the correct parent hash.
  DataChain::BlockView block_c = CreateDataChainBlock(1, block_a, "payload2_correct");

  // And add this to the data chain.
  data_chain.ReceivedBlock(block_c);

  // This should still not have been committed, as it is a conflicting block to one we have
  // received, and we are not respecting this data chain.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 1);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(0), block_a.block_hash);

  // We should still not be respecting this chain.
  ASSERT_FALSE(data_chain.IsSigningHeadCommitments());
}

TEST_F(DataChainTest, RequestUpToNewBlock) {
  // Create three data chain blocks.
  DataChain::BlockView block_a = CreateDataChainBlock(0, ZeroBlock(), "payload");
  DataChain::BlockView block_b = CreateDataChainBlock(1, block_a, "payload");
  DataChain::BlockView block_c = CreateDataChainBlock(2, block_b, "payload");

  // Add the third block.
  data_chain.ReceivedBlock(block_c);

  // The block should not be committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 0);

  // But we should have requested the missing block heights.
  auto block_requests = CollectBlockRequests();
  ASSERT_EQ(block_requests.size(), 2);
  ASSERT_EQ(block_requests[0].block_number, 0);
  ASSERT_LE(block_requests[0].requested_peers.size(),
            1 + chain_parameters.local_parameters.num_peers_to_request_data_chain_blocks);
  ASSERT_EQ(block_requests[1].block_number, 1);
  ASSERT_LE(block_requests[1].requested_peers.size(),
            1 + chain_parameters.local_parameters.num_peers_to_request_data_chain_blocks);

  // Respond to the missing block requests.
  data_chain.ReceivedBlock(block_a);
  data_chain.ReceivedBlock(block_b);

  // They should all be committed in the correct order.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 3);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(0), block_a.block_hash);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(1), block_b.block_hash);
  ASSERT_EQ(data_chain.GetCommittedBlockHash(2), block_c.block_hash);

  // We should still be respecting this chain.
  ASSERT_TRUE(data_chain.IsSigningHeadCommitments());
}

TEST_F(DataChainTest, Heartbeat) {
  // Send a heartbeat with height 2.
  DataChain::DataChainHeartbeat heartbeat;
  heartbeat.data_chain_id = data_chain_id;
  heartbeat.chain_height = 2;
  data_chain.ReceiveDataChainHeartbeat(heartbeat);

  // We should have requested the missing blocks.
  auto block_requests = CollectBlockRequests();
  ASSERT_EQ(block_requests.size(), 2);
  ASSERT_EQ(block_requests[0].block_number, 0);
  ASSERT_EQ(block_requests[1].block_number, 1);

  // Apply the missing blocks.
  DataChain::BlockView block_a = CreateDataChainBlock(0, ZeroBlock(), "payload");
  DataChain::BlockView block_b = CreateDataChainBlock(1, block_a, "payload");
  data_chain.ReceivedBlock(block_a);
  data_chain.ReceivedBlock(block_b);
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 2);

  // Send the heartbeat again.
  data_chain.ReceiveDataChainHeartbeat(heartbeat);

  // We should have made no requests.
  ASSERT_EQ(CollectBlockRequests().size(), 0);
}

TEST_F(DataChainTest, HeartbeatDDoSAmplification) {
  // Send a heartbeat with height the same as the max value of a unsigned 64 bit integer.
  DataChain::DataChainHeartbeat heartbeat;
  heartbeat.data_chain_id = data_chain_id;
  heartbeat.chain_height = std::numeric_limits<std::uint64_t>::max();

  for (std::uint64_t i = 0; i < 500; ++i) {
    // Send the heartbeat multiple times.
    data_chain.ReceiveDataChainHeartbeat(heartbeat);
  }

  for (auto& [address, messages] : this->peer_network_transport.messages_sent_to_each_peer) {
    // Ensure that we have not sent too many messages to any peer.
    ASSERT_LE(messages.size(),
              chain_parameters.local_parameters.throttler_parameters.max_data_chain_block_requests)
        << "Too many messages sent to peer: " << BytesToHex(address);
  }
}

TEST_F(DataChainTest, RequestWithReceivedBlockInMeanTime) {
  // Request up to height 1.
  data_chain.RequestBlocksUpToHeight(1);

  // We should have requested the missing block.
  auto block_requests = CollectBlockRequests();
  ASSERT_EQ(block_requests.size(), 1);
  ASSERT_EQ(block_requests[0].block_number, 0);

  // Receive the missing block via the normal flow.
  DataChain::BlockView block = CreateDataChainBlock(0, ZeroBlock(), "payload");
  data_chain.ReceivedBlock(block);
}

TEST_F(DataChainTest, ProofOfHeadCommitment) {
  // Add a new block.
  DataChain::BlockView block = CreateDataChainBlock(0, ZeroBlock(), "payload");
  data_chain.ReceivedBlock(block);

  // This should be committed.
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 1);

  // Try and get a proof of head commitment for this height.
  Optional<DataChain::ProofOfHeadCommitment> proof_of_head_commitment =
      data_chain.TryCreateHeadCommitment(1);

  // This should succeed.
  ASSERT_TRUE(proof_of_head_commitment);
  ASSERT_EQ(proof_of_head_commitment->head_commitment.data_chain_height, 1);
  ASSERT_EQ(proof_of_head_commitment->head_commitment.head_blocks.size(), 1);
  ASSERT_EQ(proof_of_head_commitment->head_commitment.head_blocks[0].block_hash, block.block_hash);
  ASSERT_EQ(proof_of_head_commitment->head_commitment.head_blocks[0].data_chain_block_resources,
            block.data_chain_block_resources);
  ASSERT_EQ(proof_of_head_commitment->head_commitment.head_blocks[0].total_resources_committed,
            block.total_resources_committed);

  // Try and get a higher proof of head commitment, which should fail.
  ASSERT_FALSE(data_chain.TryCreateHeadCommitment(2));
}

TEST_F(DataChainTest, BlockedSender) {
  // Create an encoded transaction bundle containing a single signed transaction.
  TransactionView transaction;
  transaction.execution_gas_limit = 1000000;
  TestUser sender = validator_set[2];
  std::vector<uint8_t> encoded_transaction_bundle;
  TransactionBundleEncoder::EncodeAndSignSingleTransaction(
      chain_parameters, transaction, sender.private_keys->GetECDSAPrivateKey(),
      encoded_transaction_bundle);
  smash::SmashEncoder block_encoder;
  block_encoder.Write(encoded_transaction_bundle);

  // Compress the transaction bundle and place it in a new block
  DataChainCompressor::UncompressedBlock uncompressed_block;
  uncompressed_block.data = {block_encoder.GetBuffer().begin(), block_encoder.GetBuffer().end()};
  uncompressed_block.metadata = {0, FrontendResources{0, 0, uncompressed_block.data.size()}, 0};
  DataChainCompressor compressor(chain_parameters);
  compressor.AddDataChainBlock({uncompressed_block.data, uncompressed_block.metadata});
  Optional<DataChainCompressor::CompressedBlock> compressed_block;
  while (!compressed_block) {
    compressor.CollectCompressedBlocks(
        [&](DataChainCompressor::CompressedBlock block) { compressed_block = std::move(block); });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  DataChain::BlockView block = CreateDataChainBlock(
      0, ZeroBlock(), BytesToString(compressed_block->data), uncompressed_block.data.size());

  // Blocked sender list is empty so the block should be committed.
  data_chain.ReceivedBlock(block);
  ASSERT_EQ(data_chain.GetBlockchainHeight(), 1);
  ASSERT_TRUE(data_chain.IsSigningHeadCommitments());

  // Blocked sender list contains random address so the block should still be committed.
  chain_parameters.local_parameters.blocked_senders = {AddressFromInt(0)};
  // Create a new storage database to prevent conflicts between test data chains
  StorageDatabase storage_database_a{NewTestWorkDir("data_chains"), {}};
  // Create a new data chain since chain parameters are copied on construction and can't be modified
  // at runtime.
  DataChain data_chain_a{chain_parameters, storage_database_a, protocol_outgoing_router,
                         epoch_manager,    data_chain_id,      *our_user.private_keys};
  data_chain_a.ReceivedBlock(block);
  ASSERT_EQ(data_chain_a.GetBlockchainHeight(), 1);
  ASSERT_TRUE(data_chain_a.IsSigningHeadCommitments());

  // Blocked sender list contains transaction signer address so the block should not be committed
  // and should not respect the chain.
  chain_parameters.local_parameters.blocked_senders = {sender.address};
  StorageDatabase storage_database_b{NewTestWorkDir("data_chains"), {}};
  DataChain data_chain_b{chain_parameters, storage_database_b, protocol_outgoing_router,
                         epoch_manager,    data_chain_id,      *our_user.private_keys};
  data_chain_b.ReceivedBlock(block);
  ASSERT_EQ(data_chain_b.GetBlockchainHeight(), 0);
  ASSERT_FALSE(data_chain_b.IsSigningHeadCommitments());
}