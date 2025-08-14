#include "somnia/transport/metrics_server.h"

namespace somnia {

inline GaugeMetric<double> kSecondsSinceStart{"seconds_since_start"};
inline GaugeMetric<std::uint64_t> kCyclesSinceStart{"cycles_since_start"};

MetricsServer::MetricsServer(const std::string& listen_hostname, std::uint16_t port,
                             Optional<MonotonicClock::duration> log_metrics_interval,
                             Optional<PushMetricsParameters> push_metrics_parameters) {
  spdlog::info("Starting metrics server on port {}", port);

  // Create the HTTP server.
  http_server = std::make_unique<http::Server>(event_loop, server_connection_tracker);

  // Listen to HTTP requests.
  http_server->SetRequestHandler(
      [this](http::ServerConnectionId connection_id, const http::HTTPRequest& request) {
        if (request.verb == http::HTTPVerb::GET && request.path == "/metrics") {
          // This is a request for metrics.
          spdlog::info("Request for metrics.");

          // Collect the metrics.
          std::string metrics = GetGlobalMetricsRegistry().SerialiseMetrics();

          // And respond.
          http::HTTPResponse response;
          response.status_code = 200;
          response.body = StringViewToByteSpan(metrics);
          http_server->SendResponse(connection_id, response);
          return;
        }

        // Otherwise this is an error.
        http::HTTPResponse response;
        response.status_code = 404;
        http_server->SendResponse(connection_id, response);
      });

  if (log_metrics_interval) {
    // Set a timer to log out the metrics.
    event_loop.SetRepeatedTimer(*log_metrics_interval, [] {
      // Collect the metrics.
      std::string metrics = GetGlobalMetricsRegistry().SerialiseMetrics();

      // And print them out.
      spdlog::info("Metrics: \n{}", metrics);
    });
  }

  if (push_metrics_parameters &&
      push_metrics_parameters->interval > MonotonicClock::duration::zero()) {
    spdlog::info("Pushing metrics to Metrics Proxy at {}:{}", push_metrics_parameters->host,
                 push_metrics_parameters->port);
    http_client = std::make_unique<http::Client>(event_loop, push_metrics_parameters->host,
                                                 push_metrics_parameters->port, false);

    event_loop.SetRepeatedTimer(push_metrics_parameters->interval, [this, push_metrics_parameters] {
      // Ensure that we are still connected, and reconnect if not.
      if (http_client->GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED) {
        spdlog::warn("Metrics Proxy HTTP client not connected. Attempting to reconnect.");

        // Attempt reconnection.
        http_client = std::make_unique<http::Client>(event_loop, push_metrics_parameters->host,
                                                     push_metrics_parameters->port, false);
      }

      // Serialize metrics.
      std::string metrics = GetGlobalMetricsRegistry().SerialiseMetrics();

      // Prepare HTTP request.
      http::HTTPRequest request;
      request.verb = http::HTTPVerb::POST;
      request.path = fmt::format("/metrics/job/somnia-node/instance/{}",
                                 push_metrics_parameters->instance_label);
      request.body = StringViewToByteSpan(metrics);
      request.headers["Content-Type"] = "text/plain";

      // Send HTTP request.
      http_client->SendRequest(request, [](const http::HTTPResponse& response) {
        if (response.status_code == 200) {
          spdlog::debug("Successfully pushed metrics.");
        } else {
          spdlog::error("Failed to push metrics. Status: {}", response.status_code);
        }
      });
    });
  }

  // Start the server.
  http_server->StartServer(listen_hostname, port);

  // And the background thread to run the event loop.
  background_thread =
      std::make_unique<BackgroundThread>("metrics", [this](const IsRunningFlag& running) {
        event_loop.BlockingRunEventLoop(running);
      });

  // Add a listener to update the seconds since the start metric.
  auto start_time = MonotonicClock::now();
  auto start_cycles = GetCurrentTimeCycles();
  GetGlobalMetricsRegistry().AddOnMetricsRequestListener([start_time, start_cycles] {
    double seconds_since_start =
        std::chrono::duration<double>(MonotonicClock::now() - start_time).count();
    kSecondsSinceStart.Set(seconds_since_start);
    kCyclesSinceStart.Set(GetCurrentTimeCycles() - start_cycles);
  });
}

}  // namespace somnia
