#include "somnia/storage/storage_database_protocol_sharing.h"
#include "storage_database.h"

namespace somnia {

inline PerEnumMetric<StorageKeyType, GaugeMetric<std::uint64_t>>
    kStorageDatabaseProtocolSharingMessageQueueSize{
        "storage_database_protocol_sharing_message_queue_size"};
inline PerEnumMetric<StorageKeyType, GaugeMetric<std::uint64_t>>
    kStorageDatabaseProtocolSharingRequestQueueSize{
        "storage_database_protocol_sharing_request_queue_size"};

StorageDatabaseProtocolSharing::StorageDatabaseProtocolSharing(
    StorageDatabase& storage_database, const Address& our_address,
    PeerNetworkTransportInterface& peer_network_transport,
    StorageDatabaseProtocolSharingMessageSender& message_sender)
: storage_database{storage_database}
, our_address{our_address}
, peer_network_transport{peer_network_transport}
, message_sender{message_sender} {
  workers.resize(static_cast<std::size_t>(StorageKeyType::kNumValues));
}

StorageDatabaseProtocolSharing::~StorageDatabaseProtocolSharing() {
  // Stop each of the storage key background threads.
  for (auto& worker : workers) {
    if (worker) {
      worker->background_thread.reset();
    }
  }
}

void StorageDatabaseProtocolSharing::SetupProtocolSharing(StorageKeyType storage_key_type,
                                                          StorageDatabaseValidator& validator) {
  RELEASE_ASSERT(GetStorageClassOfKeyType(storage_key_type) == StorageClass::PROTOCOL_PERMANENT ||
                 GetStorageClassOfKeyType(storage_key_type) == StorageClass::PROTOCOL_TEMPORARY);
  spdlog::info("Setting up protocol sharing for {}", storage_key_type);

  // Create the key type worker.
  std::size_t key_type_index = static_cast<std::size_t>(storage_key_type);
  RELEASE_ASSERT(!workers[key_type_index]);
  workers[key_type_index] = std::make_unique<KeyTypeWorker>();
  KeyTypeWorker& worker = *workers[key_type_index];
  worker.storage_key_type = storage_key_type;
  worker.validator = &validator;
  worker.message_sender = &message_sender;

  // Create the protocol outgoing router, used to send the resource system messages to peers.
  worker.protocol_outgoing_router =
      std::make_unique<ProtocolOutgoingRouter>(our_address, peer_network_transport);

  // Setup the event loop.
  std::string thread_name = fmt::format("sdb_ps_{}", static_cast<std::size_t>(storage_key_type));
  worker.event_loop = std::make_unique<event_loop::EventLoop>(thread_name);

  // Setup a timer to tick the worker.
  worker.event_loop->SetRepeatedTimer(std::chrono::milliseconds(1),
                                      [this, worker_ptr = &worker] { TickWorker(*worker_ptr); });

  // Setup a timer to print out the number of in-flight requests.
  worker.event_loop->SetRepeatedTimer(std::chrono::seconds(1), [worker_ptr = &worker] {
    if (worker_ptr->resource_system->GetNumInFlightRequests() > 0) {
      spdlog::info("Storage database has {} in-flight protocol requests for {}.",
                   worker_ptr->resource_system->GetNumInFlightRequests(),
                   worker_ptr->storage_key_type);
    }
  });

  // Create the resource system.
  ResourceSystemParameters resource_system_parameters =
      parameters.local_parameters.protocol_resource_system_parameters;
  resource_system_parameters.name = fmt::format("storage_database_{}", storage_key_type);
  worker.resource_system = std::make_unique<ResourceSystem<StorageKey, StorageValue>>(
      resource_system_parameters, our_address, RealClock::now(), worker);

  // Register the resource system handler.
  worker.resource_system->RegisterRequestHandler(
      [this](const StorageKey& storage_key) -> bool {
        // See if we are sharing this key type.
        std::size_t key_type_index = static_cast<std::size_t>(storage_key.key_type);
        if (key_type_index >= workers.size() || !workers[key_type_index]) {
          return false;
        }

        // Then see if we locally have the worker.
        return storage_database.HasData(storage_key);
      },
      [this](const StorageKey& storage_key) -> Optional<StorageValue> {
        // See if we are sharing this key type.
        std::size_t key_type_index = static_cast<std::size_t>(storage_key.key_type);
        if (key_type_index >= workers.size() || !workers[key_type_index]) {
          return std::nullopt;
        }

        // Then try and get the worker.
        StorageValue storage_value;
        if (storage_database.GetData(storage_key, storage_value)) {
          // We have the worker.
          return storage_value;
        } else {
          // We do not have the worker.
          return std::nullopt;
        }
      });

  // Start the background thread which runs the event loop.
  worker.background_thread = std::make_unique<BackgroundThread>(
      thread_name, [worker_ptr = &worker](const IsRunningFlag& running) {
        worker_ptr->event_loop->BlockingRunEventLoop(running);
      });
}

void StorageDatabaseProtocolSharing::RequestProtocolData(const StorageKey& key) {
  std::size_t key_type_index = static_cast<std::size_t>(key.key_type);
  if (key_type_index >= workers.size() || !workers[key_type_index]) {
    spdlog::warn(
        "Attempt to request protocol worker key {} for key type which has not had protocol "
        "sharing enabled.",
        key);
    return;
  }
  KeyTypeWorker& worker = *workers[key_type_index];

  // Enqueue the request onto the request queue for this key type.
  {
    std::lock_guard guard{worker.inflight_protocol_requests_lock};
    if (worker.inflight_protocol_requests.count(key)) {
      // We already have an in-flight protocol request for this key.
      return;
    }
  }

  // Queue the request, to be processed on the event loop thread.
  worker.request_queue.enqueue(key);

  // And update the queue size metric.
  kStorageDatabaseProtocolSharingRequestQueueSize.Get(worker.storage_key_type)
      .Set(worker.request_queue.size_approx());
}

void StorageDatabaseProtocolSharing::ReceivedMessage(
    StorageDatabaseProtocolSharingMessage message) {
  std::size_t key_type_index = static_cast<std::size_t>(message.storage_key_type);
  if (key_type_index >= workers.size() || !workers[key_type_index]) {
    // We are not protocol sharing this key type.
    return;
  }
  KeyTypeWorker& worker = *workers[key_type_index];

  while (worker.message_queue.size_approx() >=
         parameters.local_parameters.max_storage_database_protocol_sharing_messages_queued) {
    // This message queue is full. Drop the oldest messages, currently in the queue, until we are
    // under the limit.
    ResourceSystemBase::ResourceSystemMessage message;
    if (!worker.message_queue.try_dequeue(message)) {
      break;
    }
  }

  // Enqueue the message.
  worker.message_queue.enqueue(std::move(message.message));

  // And update the queue size metric.
  kStorageDatabaseProtocolSharingMessageQueueSize.Get(message.storage_key_type)
      .Set(worker.message_queue.size_approx());
}

void StorageDatabaseProtocolSharing::KeyTypeWorker::SendMessageToPeer(
    const Address& peer, ResourceSystemBase::ResourceSystemMessage resource_system_message) {
  StorageDatabaseProtocolSharingMessage message;
  message.storage_key_type = storage_key_type;
  message.message = std::move(resource_system_message);
  message_sender->SendMessageToPeer(*protocol_outgoing_router, peer, message);
}

void StorageDatabaseProtocolSharing::KeyTypeWorker::SendMessageToPeers(
    const std::vector<Address>& peers,
    ResourceSystemBase::ResourceSystemMessage resource_system_message) {
  StorageDatabaseProtocolSharingMessage message;
  message.storage_key_type = storage_key_type;
  message.message = std::move(resource_system_message);
  message_sender->SendMessageToPeers(*protocol_outgoing_router, peers, message);
}

void StorageDatabaseProtocolSharing::KeyTypeWorker::BroadcastMessageToAllPeers(
    ResourceSystemBase::ResourceSystemMessage resource_system_message) {
  StorageDatabaseProtocolSharingMessage message;
  message.storage_key_type = storage_key_type;
  message.message = std::move(resource_system_message);
  message_sender->BroadcastMessageToAllPeers(*protocol_outgoing_router, message);
}

void StorageDatabaseProtocolSharing::TickWorker(KeyTypeWorker& worker) {
  // Tick the resource system.
  worker.resource_system->Tick(RealClock::now());

  // We limit the amount of messages we process based on the approximate RAM used by this system and
  // the underlying network, to avoid flooding the networking layer.
  auto can_add_more_data = [&] {
    if (worker.protocol_outgoing_router->GetNumPendingBytes() >=
        parameters.local_parameters.max_storage_database_protocol_sharing_pending_bytes) {
      return false;
    }

    if (peer_network_transport.GetApproximateBytesUsedByNetwork() >=
        parameters.local_parameters.max_storage_database_protocol_sharing_networking_bytes) {
      return false;
    }

    return true;
  };

  // Drain the requests, until we are over our pending bytes limit.
  StorageKey storage_key;
  while (can_add_more_data() && worker.request_queue.try_dequeue(storage_key)) {
    ProcessRequestOnBackgroundThread(worker, storage_key);
  }

  // Drain the messages, until we are over our pending bytes limit.
  ResourceSystemBase::ResourceSystemMessage message;
  while (can_add_more_data() && worker.message_queue.try_dequeue(message)) {
    worker.resource_system->OnReceivedMessage(std::move(message));
  }

  // Flush the outgoing messages.
  worker.protocol_outgoing_router->FlushMessages();

  // Set the queue size metrics.
  kStorageDatabaseProtocolSharingMessageQueueSize.Get(worker.storage_key_type)
      .Set(worker.message_queue.size_approx());
  kStorageDatabaseProtocolSharingRequestQueueSize.Get(worker.storage_key_type)
      .Set(worker.request_queue.size_approx());
}

void StorageDatabaseProtocolSharing::ProcessRequestOnBackgroundThread(KeyTypeWorker& worker,
                                                                      StorageKey storage_key) {
  {
    std::lock_guard guard{worker.inflight_protocol_requests_lock};
    if (worker.inflight_protocol_requests.count(storage_key)) {
      // We already have an in-flight protocol request for this key.
      return;
    }
  }

  // This is a new request. Add the request as an in-flight request.
  {
    std::lock_guard guard{worker.inflight_protocol_requests_lock};
    worker.inflight_protocol_requests.emplace(storage_key);
  }

  // Make the request using the request system.
  spdlog::debug("Storage database requesting {} with key {}", storage_key.key_type,
                storage_key.key_data);
  worker.resource_system->RequestObject(
      std::nullopt, storage_key,
      [this, storage_key, worker_ptr = &worker](const StorageValue& value) -> bool {
        // We have received a value from the network. Validate this value using the validator for
        // this key type.
        if (!worker_ptr->validator->ValidateValue(storage_key, value)) {
          // This value is not valid. The resource system will request it from a different node.
          spdlog::warn("Storage database received invalid {} with key {}", storage_key.key_type,
                       storage_key.key_data);
          return false;
        }

        // This value is valid. Add it locally to the storage database.
        storage_database.SetData(storage_key, value);

        // This must be an in-flight request. Remove it.
        {
          std::lock_guard guard{worker_ptr->inflight_protocol_requests_lock};
          RELEASE_ASSERT(worker_ptr->inflight_protocol_requests.count(storage_key));
          worker_ptr->inflight_protocol_requests.erase(storage_key);
        }
        spdlog::debug("Storage database successfully requested {} with key {}",
                      storage_key.key_type, storage_key.key_data);
        return true;
      });
}

}  // namespace somnia
