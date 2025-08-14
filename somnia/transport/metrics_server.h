#pragma once

#include "somnia/event_loop/event_loop.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/metrics.h"
#include "somnia/transport/http_client.h"
#include "somnia/transport/http_server.h"
#include <memory>

namespace somnia {

struct PushMetricsParameters {
  std::string host;
  std::uint16_t port;
  std::string instance_label;
  MonotonicClock::duration interval;
};

struct MetricsServer {
  MetricsServer(const std::string& listen_hostname, std::uint16_t port,
                Optional<MonotonicClock::duration> log_metrics_interval,
                Optional<PushMetricsParameters> push_metrics_parameters);

  NON_COPYABLE_OR_MOVABLE(MetricsServer);

private:
  event_loop::EventLoop event_loop{"metrics_server"};
  ServerConnectionTracker server_connection_tracker{{}};
  std::unique_ptr<http::Client> http_client;
  std::unique_ptr<http::Server> http_server;
  std::unique_ptr<BackgroundThread> background_thread;
};

}  // namespace somnia
