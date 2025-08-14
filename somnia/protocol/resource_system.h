#pragma once

#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/address.h"
#include "somnia/lib/collections.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/protocol/protocol_outgoing_router.h"
#include "somnia/protocol/resource_system_parameters.h"
#include <variant>
#include <vector>

namespace somnia {

// The `ResourceSystem` is able to send requests for a resource to the entire network, and then
// select a set number of peers who respond saying they have that resource, to then send them
// that resource. This avoids the thundering herd when requesting data.
//
// This system assumes all requested data is widely available on the network.
struct ResourceSystemBase {
  // This locally identifies a particular request.
  using LocalRequestId = std::size_t;

  // The requester first broadcasts one of these to see who has this data.
  struct RequestObjectMessage {
    Address from;
    LocalRequestId caller_request_id;
    std::vector<std::uint8_t> serialised_payload;

    auto CollectProperties() const {
      return smash::Properties(from, caller_request_id, serialised_payload);
    }
  };

  // Peers who have that data then respond with one of these.
  struct ObjectAvailableMessage {
    Address from;
    LocalRequestId caller_request_id;

    auto CollectProperties() const {
      return smash::Properties(from, caller_request_id);
    }
  };

  // The original requester then selects one of the peers who sent back a `ObjectAvailableMessage`
  // message to send the full object data with this message.
  struct ObjectDataRequestMessage {
    Address from;
    LocalRequestId caller_request_id;
    std::vector<std::uint8_t> serialised_payload;

    auto CollectProperties() const {
      return smash::Properties(from, caller_request_id, serialised_payload);
    }
  };

  // That peer then sends back the data in this message.
  struct ObjectDataMessage {
    LocalRequestId caller_request_id;
    std::vector<std::uint8_t> serialised_data;

    auto CollectProperties() const {
      return smash::Properties(caller_request_id, serialised_data);
    }
  };

  using ResourceSystemMessage = TaggedVariant<
      TaggedElement<RequestObjectMessage, 1>, TaggedElement<ObjectAvailableMessage, 2>,
      TaggedElement<ObjectDataRequestMessage, 3>, TaggedElement<ObjectDataMessage, 4>>;

  struct ResourceSystemMessageSender {
    virtual ~ResourceSystemMessageSender() = default;

    virtual void SendMessageToPeer(const Address& peer, ResourceSystemMessage message) = 0;
    virtual void SendMessageToPeers(const std::vector<Address>& peers,
                                    ResourceSystemMessage message) = 0;
    virtual void BroadcastMessageToAllPeers(ResourceSystemMessage message) = 0;
  };

  ResourceSystemBase(const ResourceSystemParameters& parameters, const Address& our_address,
                     RealClock::time_point now, ResourceSystemMessageSender& message_sender);

  NON_COPYABLE_OR_MOVABLE(ResourceSystemBase)

  // Try and advance any inflight requests.
  void Tick(RealClock::time_point now);
  void OnReceivedMessage(ResourceSystemMessage&& message);
  std::uint64_t GetNumInFlightRequests() const;

protected:
  enum class RequestStatus { WAITING_FOR_AVAILABLE_MESSAGE = 0, WAITING_FOR_OBJECT_DATA = 1 };

  struct RequestData {
    LocalRequestId request_id;
    Optional<EpochNumber> epoch_number;
    std::vector<std::uint8_t> serialised_request_data;
    RequestStatus status;
    std::vector<Address> peers_who_have_object_available;
    Optional<RealClock::time_point> time_first_available_message_received;
    RealClock::duration time_to_wait_for_available_messages = std::chrono::milliseconds(5);
    RealClock::time_point request_retry_start_time;
    RealClock::time_point request_original_start_time;
    std::function<bool(const ObjectDataMessage&)> on_response;
    RealClock::duration request_timeout;
  };

  struct Metrics {
    ThreadUnsafeCounterMetric<std::uint64_t> requests_sent;
    ThreadUnsafeCounterMetric<std::uint64_t> responses_made;
    ThreadUnsafeCounterMetric<std::uint64_t> timeouts;
    ThreadUnsafeCounterMetric<std::uint64_t> failed_response_data;
    ThreadUnsafeCounterMetric<std::uint64_t> message_requests_sent;
    ThreadUnsafeCounterMetric<std::uint64_t> message_object_availability_sent;
    ThreadUnsafeCounterMetric<std::uint64_t> message_object_data_requests_sent;
    ThreadUnsafeCounterMetric<std::uint64_t> message_object_data_sent;
    HistogramMetric<std::uint64_t> full_request_latency;

    Metrics(const std::string& name);
  };

  ResourceSystemParameters parameters;
  Address our_address;
  RealClock::time_point current_time = {};
  ResourceSystemMessageSender& message_sender;
  std::function<void(const RequestObjectMessage)> on_request_handler;
  std::function<void(const ObjectDataRequestMessage)> on_object_data_request_handler;
  OrderedMap<LocalRequestId, RequestData> inflight_requests;
  // Start the request ID incrementation at a random integer to prevent different inflight requests
  // possibly having the same ID between restarts.
  LocalRequestId next_request_id = RandomInteger<std::size_t>();
  Metrics metrics;
  UnorderedMap<EpochNumber, EpochData> requested_epochs;

  void OnReceivedMessage(RequestObjectMessage&& request_object_message);
  void OnReceivedMessage(ObjectAvailableMessage&& object_available_message);
  void OnReceivedMessage(ObjectDataRequestMessage&& message);
  void OnReceivedMessage(ObjectDataMessage&& message);
  void RestartRequest(RequestData& request_data);
  virtual void DequeueQueuedRequests() = 0;
};

template <typename RequestType, typename ResponseType>
struct ResourceSystemInterface {
  virtual ~ResourceSystemInterface() = default;

  // Requests an object, with the user given request type. `on_response` can return false if the
  // response was not valid (and should therefore be retried).
  //
  // If `epoch_data` is given, only peers in that epoch will be asked for the data.
  virtual void RequestObject(Optional<const EpochData&> epoch_data,
                             const RequestType& request_payload,
                             std::function<bool(ResponseType)> on_response) = 0;

  void RegisterRequestHandler(
      std::function<Optional<ResponseType>(const RequestType&)> generate_response_handler) {
    RegisterRequestHandler([generate_response_handler](const RequestType& request) {
      return generate_response_handler(request).has_value();
    });
  }

  virtual void RegisterRequestHandler(
      std::function<bool(const RequestType&)> can_respond_handler,
      std::function<Optional<ResponseType>(const RequestType&)> generate_response_handler) = 0;
};

template <typename RequestType, typename ResponseType>
struct ResourceSystem : ResourceSystemBase, ResourceSystemInterface<RequestType, ResponseType> {
  ResourceSystem(const ResourceSystemParameters& parameters, const Address& our_address,
                 RealClock::time_point now, ResourceSystemMessageSender& message_sender)
  : ResourceSystemBase(parameters, our_address, now, message_sender) {}

  struct QueuedRequest {
    Optional<EpochNumber> epoch_number;
    RequestType request_payload;
    std::function<bool(ResponseType)> on_response;
  };
  std::deque<QueuedRequest> queued_requests;
  RealClock::time_point start_time = RealClock::now();
  std::uint64_t num_potentially_dequeued_requests_since_start = 0;

  // Requests an object, with the user given request type. `on_response` can return false if the
  // response was not valid (and should therefore be retried).
  //
  // If `epoch_data` is given, only peers in that epoch will be asked for the data.
  void RequestObject(Optional<const EpochData&> epoch_data, const RequestType& request_payload,
                     std::function<bool(ResponseType)> on_response) override {
    // Ensure the epoch data is saved.
    Optional<EpochNumber> epoch_number;
    if (epoch_data) {
      if (!requested_epochs.count(epoch_data->epoch_number)) {
        requested_epochs.emplace(epoch_data->epoch_number, *epoch_data);
      }
      epoch_number = epoch_data->epoch_number;
    }

    queued_requests.push_back({epoch_number, request_payload, on_response});
  }

  void DequeueQueuedRequests() override {
    auto milliseconds_since_start = DurationToUnixMillis(RealClock::now() - start_time);
    std::uint64_t target_num_potentially_dequeued_requests =
        (parameters.num_requests_per_second * milliseconds_since_start) / 1000;
    while (num_potentially_dequeued_requests_since_start <
           target_num_potentially_dequeued_requests) {
      if (!queued_requests.empty()) {
        // Allocate a request ID.
        LocalRequestId request_id = next_request_id++;
        QueuedRequest& queued_request = queued_requests.front();

        RequestData& request_data =
            inflight_requests.emplace(request_id, RequestData{}).first->second;
        request_data.request_id = request_id;
        request_data.epoch_number = queued_request.epoch_number;
        request_data.status = RequestStatus::WAITING_FOR_AVAILABLE_MESSAGE;

        // Set a starting request timeout. We are broadcasting the data to all peers so this can be
        // reasonably long.
        request_data.request_timeout = parameters.initial_request_timeout;

        // Add the response callback.
        std::function<bool(ResponseType)> on_response = queued_request.on_response;
        request_data.on_response = [on_response](const ObjectDataMessage& object_data_message) {
          // Deserialise the data.
          ResponseType response;
          smash::SmashDecoder reader{object_data_message.serialised_data};
          if (!reader.TryRead(response)) {
            return false;
          }

          // Response deserialised successfully, call the handler.
          return on_response(std::move(response));
        };

        // Serialise the request payload to our own buffer.
        request_data.serialised_request_data =
            smash::SerialiseToVector(queued_request.request_payload);

        request_data.request_original_start_time = current_time;
        queued_requests.pop_front();

        // Start the request.
        RestartRequest(request_data);

        metrics.requests_sent.Increment();
      }
      num_potentially_dequeued_requests_since_start++;
    }
  }

  void RegisterRequestHandler(std::function<bool(const RequestType&)> can_respond_handler,
                              std::function<Optional<ResponseType>(const RequestType&)>
                                  generate_response_handler) override {
    RELEASE_ASSERT(!on_request_handler);

    on_request_handler = [this,
                          can_respond_handler](const RequestObjectMessage& request_object_message) {
      // Deserialise the request.
      RequestType request;
      smash::SmashDecoder request_reader{request_object_message.serialised_payload};
      if (!request_reader.TryRead(request)) {
        // We could not deserialise this request.
        return;
      }

      // We could deserialise this request, see if we are able to locally respond.
      if (!can_respond_handler(request)) {
        // We could not locally respond.
        return;
      }

      // We have this object locally. Respond saying this.
      ObjectAvailableMessage object_available_message;
      object_available_message.from = our_address;
      object_available_message.caller_request_id = request_object_message.caller_request_id;
      message_sender.SendMessageToPeer(request_object_message.from,
                                       std::move(object_available_message));

      metrics.message_object_availability_sent.Increment();
    };

    on_object_data_request_handler =
        [this, generate_response_handler](const ObjectDataRequestMessage& message) {
          // Deserialise the request.
          RequestType request;
          smash::SmashDecoder request_reader{message.serialised_payload};
          if (!request_reader.TryRead(request)) {
            // We could not deserialise this request.
            return;
          }

          // Actually get the data locally.
          Optional<ResponseType> response = generate_response_handler(request);
          if (!response) {
            // We can no longer respond.
            return;
          }

          // Serialise the response to our own buffer.
          smash::SmashEncoder writer;
          writer.Write(*response);

          // Respond with the data.
          ObjectDataMessage object_data_message;
          object_data_message.caller_request_id = message.caller_request_id;
          writer.MoveIntoVector(object_data_message.serialised_data);
          message_sender.SendMessageToPeer(message.from, std::move(object_data_message));
          metrics.message_object_data_sent.Increment();
        };
  }
};

template <typename RequestType, typename ResponseType>
struct MockedResourceSystem : ResourceSystemInterface<RequestType, ResponseType> {
  struct Request {
    RequestType request;
    std::function<bool(ResponseType)> response_handler;
  };
  std::vector<Request> requests;

  virtual void RequestObject(Optional<const EpochData&> epoch_data,
                             const RequestType& request_payload,
                             std::function<bool(ResponseType)> on_response) override {
    requests.emplace_back(Request{request_payload, on_response});
  }

  virtual void RegisterRequestHandler(std::function<bool(const RequestType&)> can_respond_handler,
                                      std::function<Optional<ResponseType>(const RequestType&)>
                                          generate_response_handler) override {
    // The mocked resource system responds to requests directly using the response_handler above.
    RELEASE_ASSERT(false);
  }
};

// This message sender will store up all messages.
struct MockResourceSystemMessageSender : public ResourceSystemBase::ResourceSystemMessageSender {
  UnorderedMap<HashableAddress, std::vector<ResourceSystemBase::ResourceSystemMessage>>
      messages_sent_to_peers;
  std::vector<ResourceSystemBase::ResourceSystemMessage> messages_broadcast_to_all_peers;

  virtual void SendMessageToPeer(const Address& peer,
                                 ResourceSystemBase::ResourceSystemMessage message) {
    messages_sent_to_peers[peer].emplace_back(message);
  }

  virtual void SendMessageToPeers(const std::vector<Address>& peers,
                                  ResourceSystemBase::ResourceSystemMessage message) {
    for (const auto& peer : peers) {
      messages_sent_to_peers[peer].emplace_back(message);
    }
  }

  virtual void BroadcastMessageToAllPeers(ResourceSystemBase::ResourceSystemMessage message) {
    messages_broadcast_to_all_peers.emplace_back(message);
  }

  std::size_t GetNumUniqueRequestsSent() const {
    std::vector<std::vector<std::uint8_t>> unique_payloads;
    for (const auto& message : messages_broadcast_to_all_peers) {
      if (auto* request = std::get_if<ResourceSystemBase::RequestObjectMessage>(&message)) {
        if (!VectorContainsElement(unique_payloads, request->serialised_payload)) {
          unique_payloads.emplace_back(request->serialised_payload);
        }
      }
    }
    return unique_payloads.size();
  }
};

}  // namespace somnia