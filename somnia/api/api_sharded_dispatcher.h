#pragma once

#include "api_proxy.h"
#include "somnia/api/api_dispatcher.h"
#include "somnia/lib/logging.h"

namespace somnia::api {

// This class runs a number of background threads, running an APIDispatcher on each one. It can
// handle requests, and will send the request to the APIDispatcher with the lowest in-flight
// requests.
struct APIShardedDispatcher {
  APIShardedDispatcher(const ChainParameters& chain_parameters, StorageDatabase& storage_database,
                       ExecutionTaskQueue& execution_task_queue,
                       APISharedResources& shared_resources, crypto::PublicKeys node_public_keys,
                       APIProxy& proxy)
  : chain_parameters{chain_parameters}, execution_task_queue{execution_task_queue} {
    // Fill in the minimum and maximum speed class shard indices.
    minimum_shard_indices[static_cast<std::size_t>(APIRPCSpeed::FAST)] = 0;
    minimum_shard_indices[static_cast<std::size_t>(APIRPCSpeed::MEDIUM)] =
        chain_parameters.local_parameters.api_parameters.num_fast_api_shards;
    minimum_shard_indices[static_cast<std::size_t>(APIRPCSpeed::SLOW)] =
        chain_parameters.local_parameters.api_parameters.num_fast_api_shards +
        chain_parameters.local_parameters.api_parameters.num_medium_api_shards;
    maximum_shard_indices[static_cast<std::size_t>(APIRPCSpeed::FAST)] =
        chain_parameters.local_parameters.api_parameters.num_fast_api_shards;
    maximum_shard_indices[static_cast<std::size_t>(APIRPCSpeed::MEDIUM)] =
        chain_parameters.local_parameters.api_parameters.num_fast_api_shards +
        chain_parameters.local_parameters.api_parameters.num_medium_api_shards;
    maximum_shard_indices[static_cast<std::size_t>(APIRPCSpeed::SLOW)] =
        chain_parameters.local_parameters.api_parameters.num_fast_api_shards +
        chain_parameters.local_parameters.api_parameters.num_medium_api_shards +
        chain_parameters.local_parameters.api_parameters.num_slow_api_shards;

    // Create the shards.
    for (std::size_t shard_index = 0; shard_index < maximum_shard_indices.back(); shard_index++) {
      Shard& shard = shards.emplace_back();
      shard.shard_index = shard_index;
      shard.dispatcher = std::make_unique<APIDispatcher>(chain_parameters, storage_database,
                                                         shared_resources, node_public_keys, proxy);
      shard.request_queue =
          std::make_unique<moodycamel::BlockingReaderWriterQueue<APIDispatcher::JSONRPCParameters>>(
              1024);
      shard.active_time_metric = std::make_unique<ThreadUnsafeCounterMetric<std::uint64_t>>(
          "api_dispatcher_shard_active_time", MetricLabels{{"index", std::to_string(shard_index)}});
    }

    // Start the background threads.
    for (std::size_t shard_index = 0; shard_index < maximum_shard_indices.back(); shard_index++) {
      Shard& shard = shards[shard_index];
      shard.background_thread =
          std::make_unique<BackgroundThread>(fmt::format("api_disp_{}", shard_index),
                                             [this, shard_index](const IsRunningFlag& running) {
                                               while (running.load(std::memory_order_relaxed)) {
                                                 TickShard(shards[shard_index]);
                                               }
                                             });
    }
  }

  ~APIShardedDispatcher() {
    // Stop each shard.
    for (Shard& shard : shards) {
      shard.background_thread.reset();
    }
  }

  NON_COPYABLE_OR_MOVABLE(APIShardedDispatcher);

  void HandleJSONRequest(APIDispatcher::JSONRPCParameters json_rpc_parameters) {
    // Find out the speed class of this RPC. We can ask any dispatcher as it is fully thread safe.
    APIRPCSpeed speed_class =
        shards[0].dispatcher->GetSpeedClass(json_rpc_parameters.encoded_request);

    // Find a shard to run this request on.
    Shard& shard =
        GetShardForConnection(json_rpc_parameters.request_details.connection_id, speed_class);

    // Check to see if this shard has too many queued requests. We can respond to the callback
    // directly without queuing the response as it is fired immediately on this thread.
    if (shard.request_queue->size_approx() >=
            chain_parameters.local_parameters.api_parameters.maximum_queued_requests_per_shard ||
        response_queue.size_approx() >= chain_parameters.local_parameters.api_parameters
                                            .maximum_queued_responses_across_all_shards) {
      APIDispatcher::RespondWithTooManyRequests(std::move(json_rpc_parameters));
      return;
    }

    // Wrap the response callbacks to queue the responses.
    json_rpc_parameters.on_response =
        [this, on_response = std::move(json_rpc_parameters.on_response),
         shard_ptr = &shard](std::string encoded_response, http::HTTPStatus http_status) mutable {
          JSONMessage message;
          message.on_response = std::move(on_response);
          message.http_status = http_status;
          message.encoded_message = std::move(encoded_response);
          message.shard_index = shard_ptr->shard_index;
          response_queue.enqueue(std::move(message));
        };
    if (json_rpc_parameters.on_subscriber_event) {
      json_rpc_parameters.on_subscriber_event =
          [this, on_subscriber_event = std::move(json_rpc_parameters.on_subscriber_event),
           shard_ptr = &shard](std::string encoded_event) {
            JSONMessage message;
            message.on_subscriber_event = on_subscriber_event;
            message.http_status = 200;
            message.encoded_message = std::move(encoded_event);
            message.shard_index = shard_ptr->shard_index;
            response_queue.enqueue(std::move(message));
          };
    }

    // And enqueue the request.
    shard.request_queue->emplace(std::move(json_rpc_parameters));

    // And increment the in-flight requests.
    shard.num_requests_in_flight++;
  }

  void Tick() {
    // Dequeue the messages from each of the shards, so that the response handlers are called on the
    // main thread.
    JSONMessage message;
    while (response_queue.try_dequeue(message)) {
      if (message.on_response) {
        // This was a response. Call the response handler.
        message.on_response(std::move(message.encoded_message), message.http_status);

        // And decrement the in-flight requests.
        RELEASE_ASSERT(shards[message.shard_index].num_requests_in_flight > 0);
        shards[message.shard_index].num_requests_in_flight--;
      } else {
        // This was a subscription event.
        RELEASE_ASSERT(message.on_subscriber_event);
        message.on_subscriber_event(std::move(message.encoded_message));
      }
    }
  }

  void ConnectionClosed(ConnectionId connection_id) {
    connections.erase(connection_id);
  }

private:
  struct JSONMessage {
    http::HTTPStatus http_status;
    std::string encoded_message;
    // Exactly one of these will be set, depending on if this message is a response or a subcription
    // event.
    std::function<void(std::string, http::HTTPStatus)> on_response;
    std::function<void(std::string)> on_subscriber_event;
    std::size_t shard_index;
  };

  struct Shard {
    std::size_t shard_index;
    std::unique_ptr<moodycamel::BlockingReaderWriterQueue<APIDispatcher::JSONRPCParameters>>
        request_queue;
    std::unique_ptr<APIDispatcher> dispatcher;
    std::size_t num_requests_in_flight = 0;
    std::unique_ptr<BackgroundThread> background_thread;
    std::unique_ptr<ThreadUnsafeCounterMetric<std::uint64_t>> active_time_metric;
  };

  // For each connection, we pin a shard for all "fast" requests and a separate shard for each
  // "slow" requests. We pin the shards to keep RPCs ordered for a connection, and we need a
  // separate pin as only some of the shards can handle slow requests.
  struct ConnectionData {
    Optional<std::size_t> pinned_fast_shard;
    Optional<std::size_t> pinned_medium_shard;
    Optional<std::size_t> pinned_slow_shard;
  };

  ChainParameters chain_parameters;
  ExecutionTaskQueue& execution_task_queue;
  // We run an APIDispatcher on each shard.
  std::vector<Shard> shards;
  // We dedicate separate pools for fast, medium and slow requests, so that slow RPCs cannot starve
  // out fast ones. The first N shards are fast shards, the next N are medium, followed by the slow.
  std::array<std::uint64_t, 3> minimum_shard_indices;
  std::array<std::uint64_t, 3> maximum_shard_indices;
  // And we globally order all responses into a single queue.
  moodycamel::ConcurrentQueue<JSONMessage> response_queue;

  // We pin each connection to a single shard so that requests remain ordered.
  UnorderedMap<ConnectionId, ConnectionData> connections;

  Shard& GetShardForConnection(ConnectionId connection_id, APIRPCSpeed speed_class) {
    // First see if we have a pinned shard for this connection.
    ConnectionData& connection_data = connections[connection_id];
    switch (speed_class) {
    case APIRPCSpeed::SLOW: {
      if (connection_data.pinned_slow_shard) {
        return shards[*connection_data.pinned_slow_shard];
      }

      connection_data.pinned_slow_shard = GetBestShardForNewConnection(APIRPCSpeed::SLOW);
      return shards[*connection_data.pinned_slow_shard];
    }
    case APIRPCSpeed::MEDIUM: {
      if (connection_data.pinned_medium_shard) {
        return shards[*connection_data.pinned_medium_shard];
      }

      connection_data.pinned_medium_shard = GetBestShardForNewConnection(APIRPCSpeed::MEDIUM);
      return shards[*connection_data.pinned_medium_shard];
    }
    case APIRPCSpeed::FAST: {
      if (connection_data.pinned_fast_shard) {
        return shards[*connection_data.pinned_fast_shard];
      }

      connection_data.pinned_fast_shard = GetBestShardForNewConnection(APIRPCSpeed::FAST);
      return shards[*connection_data.pinned_fast_shard];
    }
    }
  }

  std::size_t GetBestShardForNewConnection(APIRPCSpeed speed_class) {
    std::size_t minimum_shard_index = minimum_shard_indices[static_cast<std::size_t>(speed_class)];
    std::size_t maximum_shard_index = maximum_shard_indices[static_cast<std::size_t>(speed_class)];
    std::size_t best_shard_index = minimum_shard_index;
    for (std::size_t shard_index = minimum_shard_index; shard_index < maximum_shard_index;
         shard_index++) {
      auto& shard = shards[shard_index];

      if (shard.num_requests_in_flight == 0) {
        // There are no requests on this shard. Use this shard.
        return shard_index;
      }

      if (shard.num_requests_in_flight < shards[best_shard_index].num_requests_in_flight) {
        best_shard_index = shard_index;
      }
    }

    return best_shard_index;
  }

  void TickShard(Shard& shard) {
    // Dequeue items for a short amount of time.
    APIDispatcher::JSONRPCParameters request;
    while (shard.request_queue->wait_dequeue_timed(request, std::chrono::microseconds(500))) {
      shard.active_time_metric->Increment(
          TimeCycles([&] { shard.dispatcher->HandleJSONRequest(std::move(request)); }));
    }

    // And then process any responses from the execution core.
    execution_task_queue.ApiCoreDrainResultQueue();
  }
};

}  // namespace somnia::api