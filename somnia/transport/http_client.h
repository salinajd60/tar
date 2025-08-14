#pragma once

#include "http_parser.h"
#include "somnia/event_loop/tcp.h"
#include "somnia/lib/common.h"
#include "somnia/lib/function_view.h"
#include "somnia/transport/websocket_serialisation.h"
#include <memory>

namespace somnia {
namespace http {

// This is a very simple HTTP1/1 client, built on top of our TCP libuv stack. It maintains a
// persistent TCP connection to the server, and supports HTTP pipelining.
template <bool kUseSSL = false>
struct BaseClient : event_loop::TcpClient<event_loop::NoConnectionData, kUseSSL>::Interface {
  BaseClient(event_loop::EventLoop& event_loop, const std::string& hostname, std::uint16_t port,
             const Optional<std::string>& local_address = std::nullopt)
  : hostname{hostname}, port{port}, response_parser{[this](const HTTPResponse& response) {
    // We must have a pending request if we have received data.
    if (request_queue.empty()) {
      spdlog::warn("Received unexpected HTTP response. Closing connection.");
      Close();
      return;
    }

    // Fire the response handler.
    const QueuedRequest& request = request_queue.front();
    request.on_response(response);
    request_queue.pop_front();
  }} {
    // Create and connect the TCP client.
    tcp_client = std::make_unique<TcpClient>(event_loop, *this, hostname, port, local_address);
  }

  virtual ~BaseClient() = default;

  NON_COPYABLE_OR_MOVABLE(BaseClient);

  event_loop::TcpConnectionStatus GetConnectionStatus() const {
    return tcp_client->GetConnectionStatus();
  }

  // This must be called before any response is parsed.
  void DownloadFirstResponseToFile(const std::string& file_name) {
    response_parser.DownloadNextResponseToFile(file_name);
  }

  void SendRequest(const HTTPRequest& request,
                   std::function<void(const HTTPResponse&)> on_response) {
    // Serialise the request.
    std::vector<std::uint8_t> serialised_request = request.Serialise(hostname, port);

    // And enqueue the request.
    request_queue.emplace_back(QueuedRequest{request.verb, std::move(on_response)});

    // Ask the response parser to expect this request.
    response_parser.ExpectResponseForRequest(request.verb);

    // And send this value down the socket.
    tcp_client->Write(std::move(serialised_request));
  }

  void Close() {
    // Close the TCP client.
    tcp_client->Close();
  }

  // This will make all HTTP requests from this client log out their progress when downloading the
  // response, using the given response name.
  void EnableProgressLogging(const std::string& response_name) {
    response_parser.EnableProgressLogging(response_name);
  }

private:
  using TcpClient = event_loop::TcpClient<event_loop::NoConnectionData, kUseSSL>;

  struct QueuedRequest {
    HTTPVerb request_verb;
    std::function<void(HTTPResponse)> on_response;
  };

  std::string hostname;
  std::uint16_t port;
  std::unique_ptr<TcpClient> tcp_client;
  std::deque<QueuedRequest> request_queue;
  HTTPResponseParser response_parser;

  virtual void OnClientConnected(TcpClient& client) override {}

  virtual void OnClientClosed(TcpClient& client) override {
    // The connection has closed. Fail all pending requests with a simulated non 200 status code.
    while (!request_queue.empty()) {
      http::HTTPResponse response;
      response.status_code = 1;
      response.body = StringViewToByteSpan("connection_locally_closed");
      request_queue.front().on_response(response);
      request_queue.pop_front();
    }
  }

  virtual void OnClientReceiveData(TcpClient& client, ByteSpanConst packet_data) override {
    // Feed to the response parser.
    if (!response_parser.FeedData(packet_data)) {
      // Close the connection.
      Close();
    }
  }
};

// These are typed to use SSL or not.
using InsecureClient = BaseClient<false>;
using SSLClient = BaseClient<true>;

// This is a wrapper client which is able to use SSL or not based on a runtime flag.
struct Client {
  Client(event_loop::EventLoop& event_loop, const std::string& hostname, std::uint16_t port,
         bool use_ssl, const Optional<std::string>& local_address = std::nullopt)
  : event_loop{event_loop}
  , hostname{hostname}
  , port{port}
  , local_address{local_address}
  , use_ssl{use_ssl} {
    Reconnect();
  }

  // The returned HTTP client must be kept alive while the request is made, and can be destroyed to
  // cancel the request.
  static std::unique_ptr<Client>
  RunSingleGETRequest(event_loop::EventLoop& event_loop, const std::string& url,
                      std::function<void(const HTTPResponse&)> on_response) {
    // Parse the URL.
    std::string protocol;
    std::string hostname;
    std::uint16_t port;
    std::string path;
    ParseURL(url, protocol, hostname, port, path);

    // Create an HTTP client which will connect to this server.
    auto http_client = std::make_unique<Client>(event_loop, hostname, port, protocol == "https");

    // Run the HTTP request.
    HTTPRequest http_request;
    http_request.verb = HTTPVerb::GET;
    http_request.path = path;
    http_client->SendRequest(http_request, std::move(on_response));
    return http_client;
  }

  // All in-flight requests will be dropped if the HTTP client is reconnected.
  void Reconnect() {
    if (use_ssl) {
      ssl_client = std::make_unique<SSLClient>(event_loop, hostname, port, local_address);
    } else {
      insecure_client = std::make_unique<InsecureClient>(event_loop, hostname, port, local_address);
    }
  }

  event_loop::TcpConnectionStatus GetConnectionStatus() const {
    if (insecure_client) {
      return insecure_client->GetConnectionStatus();
    } else {
      return ssl_client->GetConnectionStatus();
    }
  }

  void SendRequest(const HTTPRequest& request,
                   std::function<void(const HTTPResponse&)> on_response) {
    if (insecure_client) {
      insecure_client->SendRequest(request, std::move(on_response));
    } else {
      ssl_client->SendRequest(request, std::move(on_response));
    }
  }

  void Close() {
    if (insecure_client) {
      insecure_client->Close();
    } else {
      ssl_client->Close();
    }
  }

  void EnableProgressLogging(const std::string& response_name) {
    if (insecure_client) {
      insecure_client->EnableProgressLogging(response_name);
    } else {
      ssl_client->EnableProgressLogging(response_name);
    }
  }

  void DownloadFirstResponseToFile(const std::string& file_name) {
    if (insecure_client) {
      insecure_client->DownloadFirstResponseToFile(file_name);
    } else {
      ssl_client->DownloadFirstResponseToFile(file_name);
    }
  }

private:
  event_loop::EventLoop& event_loop;
  std::string hostname;
  std::uint16_t port;
  Optional<std::string> local_address;
  bool use_ssl;

  std::unique_ptr<InsecureClient> insecure_client;
  std::unique_ptr<SSLClient> ssl_client;
};

}  // namespace http
}  // namespace somnia