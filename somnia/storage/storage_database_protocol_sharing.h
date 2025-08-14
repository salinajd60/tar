#pragma once

#include "somnia/event_loop/delegate.h"
#include "somnia/lib/common.h"
#include "somnia/protocol/resource_system.h"
#include "storage_key.h"

namespace somnia {

struct StorageDatabaseValidator;
struct StorageDatabase;

struct StorageDatabaseProtocolSharingMessage {
  StorageKeyType storage_key_type;
  ResourceSystemBase::ResourceSystemMessage message;

  auto CollectProperties() const {
    return smash::Properties(storage_key_type, message);
  }
};

// The `StorageDatabaseProtocolSharing` needs to be able to send
// `StorageDatabaseProtocolSharingMessage` messages over the protocol network, but to do that it
// would need to be linked to the `ProtocolMessageSerialiser` instance for that message. We abstract
// this out to the user of the storage database, and only require this instance if the user wishes
// to enable protocol sharing. This avoids all tests that use the storage database needing to link
// to a `ProtocolMessageSerialiser` instance for that message type.
struct StorageDatabaseProtocolSharingMessageSender {
  virtual ~StorageDatabaseProtocolSharingMessageSender() = default;

  virtual void SendMessageToPeer(ProtocolOutgoingRouter& protocol_outgoing_router,
                                 const Address& peer,
                                 const StorageDatabaseProtocolSharingMessage& message) = 0;
  virtual void SendMessageToPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                                  const std::vector<Address>& peers,
                                  const StorageDatabaseProtocolSharingMessage& message) = 0;
  virtual void BroadcastMessageToAllPeers(ProtocolOutgoingRouter& protocol_outgoing_router,
                                          const StorageDatabaseProtocolSharingMessage& message) = 0;
};

// This class is responsible for sharing protocol storage key entries between peers. A user of the
// storage database can request PROTOCOL_PERMANENT or PROTOCOL_TEMPORARY data if it is locally
// missing, and this class will use a dedicated ResourceSystem for each key type to trustlessly
// request the data from peers.
//
// This class runs a dedicated background thread for each storage key type, so that heavy key types
// (e.g. SNAPSHOT_BLOBS) do not starve lower throughput but critical key types (e.g.
// DATA_CHAIN_BLOCKs).
struct StorageDatabaseProtocolSharing {
  StorageDatabaseProtocolSharing(StorageDatabase& storage_database, const Address& our_address,
                                 PeerNetworkTransportInterface& peer_network_transport,
                                 StorageDatabaseProtocolSharingMessageSender& message_sender);
  ~StorageDatabaseProtocolSharing();

  // This will enable protocol sharing for this storage key type. This method is not thread safe.
  // `validator` must outlive this class.
  void SetupProtocolSharing(StorageKeyType storage_key_type, StorageDatabaseValidator& validator);
  // This can be called from any thread after all calls to SetupProtocolSharing. It will request
  // this key type from peers.
  void RequestProtocolData(const StorageKey& key);
  // This can also be called from any thread after all calls to SetupProtocolSharing.
  void ReceivedMessage(StorageDatabaseProtocolSharingMessage message);

private:
  struct KeyTypeWorker : ResourceSystemBase::ResourceSystemMessageSender {
    StorageKeyType storage_key_type;
    StorageDatabaseValidator* validator;
    StorageDatabaseProtocolSharingMessageSender* message_sender;
    std::unique_ptr<ProtocolOutgoingRouter> protocol_outgoing_router;
    std::unique_ptr<ResourceSystem<StorageKey, StorageValue>> resource_system;
    std::unique_ptr<event_loop::EventLoop> event_loop;
    UnorderedSet<StorageKey> inflight_protocol_requests;
    FastLock inflight_protocol_requests_lock;
    moodycamel::ConcurrentQueue<StorageKey> request_queue;
    moodycamel::ConcurrentQueue<ResourceSystemBase::ResourceSystemMessage> message_queue;
    // We run each resource system on a dedicated background thread, so that one key type cannot
    // starve another one.
    std::unique_ptr<BackgroundThread> background_thread;

    void
    SendMessageToPeer(const Address& peer,
                      ResourceSystemBase::ResourceSystemMessage resource_system_message) override;
    void
    SendMessageToPeers(const std::vector<Address>& peers,
                       ResourceSystemBase::ResourceSystemMessage resource_system_message) override;
    void BroadcastMessageToAllPeers(
        ResourceSystemBase::ResourceSystemMessage resource_system_message) override;
  };

  StorageDatabaseParameters parameters;
  StorageDatabase& storage_database;
  Address our_address;
  PeerNetworkTransportInterface& peer_network_transport;
  StorageDatabaseProtocolSharingMessageSender& message_sender;
  std::vector<std::unique_ptr<KeyTypeWorker>> workers;

  void TickWorker(KeyTypeWorker& worker);
  void ProcessRequestOnBackgroundThread(KeyTypeWorker& worker, StorageKey storage_key);
};

}  // namespace somnia
