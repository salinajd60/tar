#include "somnia/protocol/resource_system.h"

namespace somnia {

ResourceSystemBase::ResourceSystemBase(const ResourceSystemParameters& parameters,
                                       const Address& our_address, RealClock::time_point now,
                                       ResourceSystemMessageSender& message_sender)
: parameters{parameters}
, our_address{our_address}
, current_time{now}
, message_sender{message_sender}
, metrics{parameters.name} {}

ResourceSystemBase::Metrics::Metrics(const std::string& name)
: requests_sent{"resource_system_requests", {{"type", name}}}
, responses_made{"resource_system_responses", {{"type", name}}}
, timeouts{"resource_system_timeouts", {{"type", name}}}
, failed_response_data{"resource_system_failed_response_data", {{"type", name}}}
, message_requests_sent{"resource_system_messages", {{"type", name}, {"message", "request"}}}
, message_object_availability_sent{"resource_system_messages",
                                   {{"type", name}, {"message", "object_availability"}}}
, message_object_data_requests_sent{"resource_system_messages",
                                    {{"type", name}, {"message", "object_data_request"}}}
, message_object_data_sent{"resource_system_messages", {{"type", name}, {"message", "object_data"}}}
, full_request_latency{"resource_system_full_request_latency_ms",
                       {{"type", name}},
                       {1, 10, 100, 500, 1000, 3000, 10000, 30000}} {}

void ResourceSystemBase::Tick(RealClock::time_point now) {
  current_time = now;
  OrderedSet<LocalRequestId> requests_to_process;
  for (const auto& [request_id, _] : inflight_requests) {
    requests_to_process.emplace(request_id);
  }

  DequeueQueuedRequests();

  for (LocalRequestId request_id : requests_to_process) {
    DEBUG_ASSERT(inflight_requests.count(request_id));
    RequestData& request = inflight_requests.at(request_id);

    if (request.status == RequestStatus::WAITING_FOR_AVAILABLE_MESSAGE &&
        request.time_first_available_message_received &&
        now >= *request.time_first_available_message_received +
                request.time_to_wait_for_available_messages) {
      // We have waited some time after our first received available data message. Choose N random
      // peers and request the data.
      RELEASE_ASSERT(request.peers_who_have_object_available.size() > 0);
      std::size_t num_peers_to_request_data_from = std::min<std::size_t>(
          parameters.num_peers_to_request, request.peers_who_have_object_available.size());
      std::vector<Address> peers_to_request_data_from;
      for (std::size_t i = 0; i < num_peers_to_request_data_from; i++) {
        const Address& peer = request.peers_who_have_object_available[RandomInteger<std::size_t>(
            0, request.peers_who_have_object_available.size() - 1)];
        peers_to_request_data_from.emplace_back(peer);
      }

      // Send a request for the full data to these peers.
      ObjectDataRequestMessage data_request_message;
      data_request_message.from = our_address;
      data_request_message.caller_request_id = request_id;
      data_request_message.serialised_payload = request.serialised_request_data;
      message_sender.SendMessageToPeers(peers_to_request_data_from,
                                        std::move(data_request_message));

      // And change the local state.
      request.status = RequestStatus::WAITING_FOR_OBJECT_DATA;

      metrics.message_object_data_requests_sent.Increment(peers_to_request_data_from.size());
    }

    if (now > request.request_retry_start_time + request.request_timeout) {
      // The request timed out. Increase the timeout and retry.
      request.request_timeout *= 2;
      request.request_timeout =
          std::min<RealClock::duration>(request.request_timeout, parameters.max_request_timeout);
      spdlog::log(request.request_timeout == parameters.max_request_timeout ? spdlog::level::warn
                                                                            : spdlog::level::debug,
                  "Request for object type {} timed out (ID {}). Restarting with {} timeout.",
                  parameters.name, request_id,
                  std::chrono::duration<double>(request.request_timeout).count());
      metrics.timeouts.Increment();
      RestartRequest(request);
    }
  }
}

void ResourceSystemBase::OnReceivedMessage(ResourceSystemMessage&& message) {
  Match(std::move(message), [&](auto&& m) { OnReceivedMessage(std::move(m)); });
}

std::uint64_t ResourceSystemBase::GetNumInFlightRequests() const {
  return inflight_requests.size();
}

void ResourceSystemBase::OnReceivedMessage(RequestObjectMessage&& request_object_message) {
  DEBUG_ASSERT(on_request_handler);
  on_request_handler(request_object_message);
}

void ResourceSystemBase::OnReceivedMessage(ObjectAvailableMessage&& object_available_message) {
  // Lookup the request.
  auto request_it = inflight_requests.find(object_available_message.caller_request_id);
  if (request_it == inflight_requests.end()) {
    // This request has already been fully handled.
    return;
  }

  RequestData& request_data = request_it->second;
  // See if this request has already sent a request for the data itself.
  if (request_data.status != RequestStatus::WAITING_FOR_AVAILABLE_MESSAGE) {
    return;
  }

  // This peer has this data.
  request_data.peers_who_have_object_available.emplace_back(object_available_message.from);
  if (!request_data.time_first_available_message_received) {
    request_data.time_first_available_message_received = current_time;
  }
}

void ResourceSystemBase::OnReceivedMessage(ObjectDataRequestMessage&& message) {
  DEBUG_ASSERT(on_object_data_request_handler);
  on_object_data_request_handler(message);
}

void ResourceSystemBase::OnReceivedMessage(ObjectDataMessage&& message) {
  // Lookup the request.
  auto request_it = inflight_requests.find(message.caller_request_id);
  if (request_it == inflight_requests.end()) {
    // This request has already been fully handled.
    return;
  }

  // We have received a response to this request.
  RequestData& request_data = request_it->second;

  // Call the callback.
  bool response_succeeded = request_data.on_response(message);

  if (response_succeeded) {
    // The response was successfully accepted. Record the metrics and close the request.
    metrics.responses_made.Increment();
    metrics.full_request_latency.Observe(
        DurationToUnixMillis(current_time - request_data.request_original_start_time));
    inflight_requests.erase(message.caller_request_id);
  } else {
    spdlog::warn("Resource system request on {} succeeded but we locally did not accept the data.",
                 parameters.name);
    metrics.failed_response_data.Increment();
  }
}

void ResourceSystemBase::RestartRequest(RequestData& request_data) {
  // Reset the status.
  request_data.status = RequestStatus::WAITING_FOR_AVAILABLE_MESSAGE;

  // Set the start time.
  request_data.request_retry_start_time = current_time;

  // Double the time to wait for available messages every time we restart.
  request_data.time_to_wait_for_available_messages *= 2;
  request_data.time_to_wait_for_available_messages = std::min<RealClock::duration>(
      request_data.time_to_wait_for_available_messages, std::chrono::seconds(4));

  // Reset the available peers.
  request_data.peers_who_have_object_available.clear();
  request_data.time_first_available_message_received.reset();

  // Build the request object.
  RequestObjectMessage request_object_message;
  request_object_message.from = our_address;
  request_object_message.caller_request_id = request_data.request_id;
  request_object_message.serialised_payload = request_data.serialised_request_data;

  // And broadcast this request to all peers.
  if (request_data.epoch_number) {
    RELEASE_ASSERT(requested_epochs.count(*request_data.epoch_number));
    const EpochData& epoch_data = requested_epochs.at(*request_data.epoch_number);
    message_sender.SendMessageToPeers(epoch_data.committee_node_addresses,
                                      std::move(request_object_message));
  } else {
    message_sender.BroadcastMessageToAllPeers(std::move(request_object_message));
  }

  metrics.message_requests_sent.Increment();
}

}  // namespace somnia