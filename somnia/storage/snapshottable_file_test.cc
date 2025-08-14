#include "somnia/storage/snapshottable_file.h"

#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/storage/storage_key.h"
#include "somnia/test/common.h"
#include "somnia/transport/peer_network.h"

#include <gtest/gtest.h>

using namespace somnia;

// Implement the serialiser for StorageDatabaseProtocolSharingMessage to just serialise it directly.
template <>
inline void ProtocolMessageSerialiser<StorageDatabaseProtocolSharingMessage>::EncodeProtocolMessage(
    smash::SmashEncoder& encoder, const StorageDatabaseProtocolSharingMessage& message) {
  encoder.Write(message);
}

// And create a `StorageDatabaseProtocolSharingMessageSender` that can use this serialiser.
struct TestStorageDatabaseProtocolSharingMessageSender
: StorageDatabaseProtocolSharingMessageSender {
  void SendMessageToPeer(ProtocolOutgoingRouter& protocol_outgoing_router, const Address& peer,
                         const StorageDatabaseProtocolSharingMessage& message) override {
    protocol_outgoing_router.SendMessageToPeer(peer, message);
  }

  void SendMessageToPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                          const std::vector<Address>& peers,
                          const StorageDatabaseProtocolSharingMessage& message) override {
    protocol_outgoing_router.BroadcastMessageToPeers(peers, message);
  }

  void BroadcastMessageToAllPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                                  const StorageDatabaseProtocolSharingMessage& message) override {
    protocol_outgoing_router.BroadcastMessageToAllPeers(message);
  }
};

struct SnapshottableFileTest : ::testing::Test {
  StorageDatabase storage_database{NewTestWorkDir("storage_db"), {}};
  UntrustedStorageDatabaseValidator protocol_validator;
  MockedPeerNetworkTransport peer_network_transport;
  TestStorageDatabaseProtocolSharingMessageSender message_sender;

  SnapshottableFileTest() {
    // Setup protocol sharing of the snapshot blobs.
    storage_database.SetupProtocolSharing(AddressFromInt(1), peer_network_transport,
                                          message_sender);
    storage_database.AddValidator(StorageKeyType::SNAPSHOT_BLOB, protocol_validator);
    storage_database.AllowProtocolSharing(StorageKeyType::SNAPSHOT_BLOB);
  }

  std::vector<std::uint8_t> CreateData(char character, std::size_t num_bytes) {
    std::vector<std::uint8_t> data;
    data.resize(num_bytes, static_cast<std::uint8_t>(character));
    return data;
  }
};

TEST_F(SnapshottableFileTest, Test) {
  std::filesystem::path test_dir = NewTestWorkDir("snapshottable_file_test");
  // Create a snapshottable file.
  SnapshottableFile snapshottable_file(test_dir);

  // Add 2.5 chunks of data.
  auto data = CreateData('a', (SnapshottableFile::kChunkSizeBytes * 5) / 2);
  snapshottable_file.Append(data);
  ASSERT_EQ(snapshottable_file.SizeBytes(), data.size());

  // Take a snapshot.
  Hash snapshot = snapshottable_file.CreateSnapshot(storage_database);
  std::vector<Hash> accessed_snapshot_blobs;
  ASSERT_TRUE(SnapshottableFile::EnsureDataForSnapshot(
      storage_database, snapshot, accessed_snapshot_blobs, StorageKeyType::SNAPSHOT_BLOB, false));
  ASSERT_GE(accessed_snapshot_blobs.size(), 1);
  ASSERT_BYTES_EQ(accessed_snapshot_blobs[0], snapshot);

  // Then create another snapshottable file.
  SnapshottableFile other_snapshottable_file(test_dir);

  // And load the snapshot.
  accessed_snapshot_blobs.clear();
  ASSERT_TRUE(SnapshottableFile::EnsureDataForSnapshot(
      storage_database, snapshot, accessed_snapshot_blobs, StorageKeyType::SNAPSHOT_BLOB, false));
  ASSERT_GE(accessed_snapshot_blobs.size(), 1);
  ASSERT_BYTES_EQ(accessed_snapshot_blobs[0], snapshot);
  other_snapshottable_file.LoadSnapshot(storage_database, snapshot);
  ASSERT_EQ(snapshottable_file.SizeBytes(), other_snapshottable_file.SizeBytes());

  // Read the original file.
  {
    std::vector<std::uint8_t> read_data;
    read_data.resize(data.size());
    snapshottable_file.Read(0, read_data);
    ASSERT_EQ(read_data, data);
  }

  // Read the second file.
  {
    std::vector<std::uint8_t> read_data;
    read_data.resize(data.size());
    other_snapshottable_file.Read(0, read_data);
    ASSERT_EQ(read_data, data);
  }

  // Append more data onto both files.
  auto second_data = CreateData('b', SnapshottableFile::kChunkSizeBytes + 1000);
  snapshottable_file.Append(second_data);
  other_snapshottable_file.Append(second_data);
  ASSERT_EQ(snapshottable_file.SizeBytes(), data.size() + second_data.size());
  ASSERT_EQ(other_snapshottable_file.SizeBytes(), data.size() + second_data.size());

  // Then make sure the snapshots are equal.
  ASSERT_EQ(snapshottable_file.CreateSnapshot(storage_database),
            other_snapshottable_file.CreateSnapshot(storage_database));

  // Clear both files.
  snapshottable_file.Clear();
  other_snapshottable_file.Clear();
  ASSERT_EQ(snapshottable_file.SizeBytes(), 0);
  ASSERT_EQ(other_snapshottable_file.SizeBytes(), 0);
}
