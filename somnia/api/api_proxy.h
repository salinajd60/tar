#pragma once

#include "api_client.h"
#include "api_client.impl.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"

namespace somnia::api {

inline ThreadSafeCounterMetric<std::uint64_t> kApiProxyNumRequestsMetric{"api_proxy_num_requests"};
inline GaugeMetric<std::uint64_t> kApiProxyNumInFlightRequestsMetric{
    "api_proxy_num_in_flight_requests"};

// Each node can optionally be configured to use an "API proxy". Any RPCs where the node does not
// locally have the correct data to serve the RPC (e.g. the node started after the time period being
// requested), will have the RPCs proxied to another node to serve the request.
//
// This can be used to launch RPC nodes on fresh storage databases, meaning any RPCs requesting
// state since the RPC node started, or live state, will be served on the RPC node, but RPCs for old
// data before that node starts will be sent to a full archive node. The expectation here is that
// most RPCs are asking for recent data, which is typically the case.
//
struct APIProxy {
  APIProxy(const APIParameters& parameters) : parameters{parameters} {
    if (!parameters.proxy_websocket_url) {
      // The proxy is disabled.
      return;
    }

    // Create the event loop.
    event_loop = std::make_unique<event_loop::EventLoop>("api_proxy");

    // Run the tick on the event loop.
    event_loop->SetRepeatedTimer(std::chrono::milliseconds(1), [this] { Tick(); });

    // Connect the API client.
    ReconnectClient();

    // Then start the background thread to run the event loop.
    background_thread = std::make_unique<BackgroundThread>(
        "api_proxy", [this](IsRunningFlag& running) { event_loop->BlockingRunEventLoop(running); });
  }

  NON_COPYABLE_OR_MOVABLE(APIProxy)

  bool ProxyIsEnabled() const {
    return parameters.proxy_websocket_url.has_value();
  }

  // This can be ran from any thread.
  template <typename HandlerType>
  void ProxyRequest(typename HandlerType::Request request,
                    std::function<void(RPCResult<typename HandlerType::Response>)> on_response) {
    RELEASE_ASSERT(ProxyIsEnabled());

    if (num_in_flight_requests >= parameters.max_num_in_flight_proxied_rpcs) {
      // There are too many in-flight requests. Fire the callback immediately.
      on_response(RPCError{"too many proxy requests in flight"});
      return;
    }

    // Queue up a lambda which will send this request on the event loop thread.
    num_in_flight_requests.fetch_add(1);
    kApiProxyNumRequestsMetric.Increment();
    request_queue.enqueue(
        [this, request = std::move(request), on_response = std::move(on_response)] {
          api_client->RunRequest<HandlerType>(
              std::move(request), [this, on_response = std::move(on_response)](auto response) {
                // Fire the response callback.
                on_response(std::move(response));

                // And remove this as an in-flight request.
                num_in_flight_requests.fetch_sub(1);
              });
        });
  }

private:
  APIParameters parameters;
  std::unique_ptr<event_loop::EventLoop> event_loop;
  std::unique_ptr<APIClient> api_client;
  // We queue up requests as erased lambdas that get ran on the event loop thread.
  moodycamel::ConcurrentQueue<std::function<void()>> request_queue;
  std::atomic<std::int64_t> num_in_flight_requests = 0;
  std::unique_ptr<BackgroundThread> background_thread;

  void Tick() {
    RELEASE_ASSERT(api_client);
    if (api_client->GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED) {
      // The API client has disconnected. Reconnect it.
      spdlog::info("APIProxy client has disconnected with {} requests in-flight. Reconnecting.",
                   num_in_flight_requests.load());
      ReconnectClient();
    }

    // Process any requests now we are on the event loop thread.
    std::function<void()> request_functions;
    while (request_queue.try_dequeue(request_functions)) {
      request_functions();
    }

    // And update the metrics.
    kApiProxyNumInFlightRequestsMetric.Set(num_in_flight_requests);
  }

  void ReconnectClient() {
    if (api_client) {
      // Fail all in-flight requests as the client has disconnected.
      api_client->FailAllInFlightRequests(RPCError{"proxy disconnected"});
    }

    // Then reconnect the API client.
    RELEASE_ASSERT(parameters.proxy_websocket_url);
    api_client = std::make_unique<APIClient>(parameters.proxy_api_client_parameters, *event_loop,
                                             *parameters.proxy_websocket_url);
  }
};

}  // namespace somnia::api