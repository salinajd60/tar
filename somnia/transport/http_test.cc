#include "fuzztest/fuzztest.h"
#include "http_client.h"
#include "http_server.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>

using namespace somnia;

std::vector<std::uint8_t> DataFromString(std::string message) {
  std::vector<std::uint8_t> data;
  data.insert(data.end(), reinterpret_cast<const std::uint8_t*>(message.data()),
              reinterpret_cast<const std::uint8_t*>(message.data()) + message.size());
  return data;
}

std::string DataToString(ByteSpanConst data) {
  std::string value;
  value.insert(value.end(), reinterpret_cast<const char*>(data.data()),
               reinterpret_cast<const char*>(data.data()) + data.size());
  return value;
}

std::vector<std::uint8_t> IncrementingData() {
  static std::size_t next_command_index = 0;
  return DataFromString(std::string("command_") + std::to_string(next_command_index++));
}

TEST(HTTPTest, HTTP) {
  // We run the test until the server and the clients have received at least ten messages each.
  std::atomic<std::size_t> num_messages_received_by_server = 0;
  std::atomic<std::size_t> num_messages_received_by_clients = 0;
  std::atomic_bool test_still_running = true;

  // Create the server.
  std::thread server_thread([&] {
    event_loop::EventLoop event_loop{"server"};
    ServerConnectionTracker connection_tracker{{}};
    http::Server server{event_loop, connection_tracker};
    server.SetOnOpenHandler(
        [&](auto connection_id) { spdlog::info("server received connection"); });
    server.SetRequestHandler([&](auto connection_id, const http::HTTPRequest& request) {
      spdlog::info("server received request: {}", request.path);
      RELEASE_ASSERT(request.verb == http::HTTPVerb::POST);
      RELEASE_ASSERT(request.path == "/test");
      RELEASE_ASSERT(request.headers.count("myheader"));
      RELEASE_ASSERT(request.headers.at("myheader") == "Hello");
      RELEASE_ASSERT(BytesToString(request.body) == "hello");

      http::HTTPResponse response;
      response.status_code = 200;
      response.headers["MyResponse"] = "HelloResponse";
      auto body = StringToBytes("response");
      response.body = body;
      server.SendResponse(connection_id, response);
      num_messages_received_by_server++;

      if (num_messages_received_by_server >= 10 && num_messages_received_by_clients >= 10) {
        // Finish the test.
        test_still_running = false;
      }
    });
    server.StartServer("0.0.0.0", 8003);
    ASSERT_TRUE(event_loop.BlockingRunEventLoopUntilTrueWithTimeout(
        std::chrono::seconds(10), [&]() { return !test_still_running; }));
  });

  // Create the clients.
  std::vector<std::thread> client_threads;
  for (std::size_t i = 0; i < 1; i++) {
    client_threads.emplace_back([&] {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      event_loop::EventLoop event_loop{"client"};
      http::Client client{event_loop, "127.0.0.1", 8003, false};

      http::HTTPRequest request;
      request.verb = http::HTTPVerb::POST;
      request.path = "/test";
      request.headers["MyHeader"] = "Hello";
      auto body = StringToBytes("hello");
      request.body = body;

      auto on_response = [&](const http::HTTPResponse& response) {
        spdlog::info("Received response: {}", BytesToString(response.body));
        RELEASE_ASSERT(response.status_code == 200);
        RELEASE_ASSERT(response.headers.count("MyResponse"));
        RELEASE_ASSERT(response.headers.at("MyResponse") == "HelloResponse");
        RELEASE_ASSERT(BytesToString(response.body) == "response");
        num_messages_received_by_clients++;
      };

      // Send a request immediately after connecting.
      client.SendRequest(request, on_response);

      // Then send more requests on the same connection.
      event_loop.SetRepeatedTimer(std::chrono::milliseconds(100),
                                  [&]() { client.SendRequest(request, on_response); });

      ASSERT_TRUE(event_loop.BlockingRunEventLoopUntilTrueWithTimeout(
          std::chrono::seconds(10), [&]() { return !test_still_running; }));
    });
  }

  for (auto& thread : client_threads) {
    thread.join();
  }
  server_thread.join();

  ASSERT_FALSE(test_still_running);
}

TEST(HTTPTest, TooManyConnections) {
  // Create an event loop.
  event_loop::EventLoop event_loop{"ws"};

  // Create a server.
  ServerConnectionTrackerParameters connection_tracker_parameters;
  connection_tracker_parameters.max_connections = 2;
  ServerConnectionTracker connection_tracker{connection_tracker_parameters};
  http::Server server{event_loop, connection_tracker};

  // And start the server.
  server.StartServer("0.0.0.0", 8003);

  // Then create three clients, only starting each one after the other one has connected.
  http::Client client_a{event_loop, "127.0.0.1", 8003, false};
  while (client_a.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  http::Client client_b{event_loop, "127.0.0.1", 8003, false};
  while (client_b.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  http::Client client_c{event_loop, "127.0.0.1", 8003, false};
  while (client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_c should then get disconnected immediately after connecting. Wait for this to happen.
  while (client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::DISCONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_c should have been disconnected, as it is over the connection limit.
  ASSERT_EQ(client_a.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);
  ASSERT_EQ(client_c.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
}

TEST(HTTPTest, TooBigWriteConnection) {
  // Create an event loop.
  event_loop::EventLoop event_loop{"ws"};

  // Create a server.
  ServerConnectionTrackerParameters connection_tracker_parameters;
  connection_tracker_parameters.max_bytes_across_all_connections = 100000;
  ServerConnectionTracker connection_tracker{connection_tracker_parameters};
  http::Server server{event_loop, connection_tracker};

  // And listen to responses from the clients.
  server.SetRequestHandler(
      [&server](http::ServerConnectionId connection_id, const http::HTTPRequest& request) {
        if (request.path == "/client_a") {
          // We first send a large response, but just under the limit, to client A.
          std::vector<std::uint8_t> large_message;
          large_message.resize(90000, 'A');
          http::HTTPResponse response;
          response.status_code = 200;
          response.body = large_message;
          server.SendResponse(connection_id, response);
        } else if (request.path == "/client_b") {
          // We send a large response to client B, but smaller than client A.
          std::vector<std::uint8_t> large_message;
          large_message.resize(50000, 'B');
          http::HTTPResponse response;
          response.status_code = 200;
          response.body = large_message;
          server.SendResponse(connection_id, response);
        } else {
          // We send a very large response to client C, over the limit.
          std::vector<std::uint8_t> large_message;
          large_message.resize(200000, 'C');
          http::HTTPResponse response;
          response.status_code = 200;
          response.body = large_message;
          server.SendResponse(connection_id, response);
        }
      });

  // And start the server.
  server.StartServer("0.0.0.0", 8003);

  // Then create three clients.
  http::Client client_a{event_loop, "127.0.0.1", 8003, false, "127.0.0.1"};
  http::Client client_b{event_loop, "127.0.0.1", 8003, false, "127.0.0.2"};
  http::Client client_c{event_loop, "127.0.0.1", 8003, false, "127.0.0.3"};

  // Tick the clients and server until they are connected.
  while (client_a.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_b.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // And send an identifying request from the first two clients.
  {
    http::HTTPRequest request;
    request.path = "/client_a";
    client_a.SendRequest(request, [](auto) {});
  }
  {
    http::HTTPRequest request;
    request.path = "/client_b";
    client_b.SendRequest(request, [](auto) {});
  }

  // And tick the clients and server until one has been disconnected.
  while (!(client_a.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED ||
           client_b.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED)) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_a should have been disconnected, as it was using the most bytes.
  ASSERT_EQ(client_a.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);

  // Then send an identifying request from client_c.
  {
    http::HTTPRequest request;
    request.path = "/client_c";
    client_c.SendRequest(request, [](auto) {});
  }

  // And tick until that client has disconnected.
  while (client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::DISCONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_c should have been disconnected, and client_b should still be alive.
  ASSERT_EQ(client_c.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);
}

TEST(HTTPTest, TooBigReadConnection) {
  // Create an event loop.
  event_loop::EventLoop event_loop{"ws"};

  // Create a server.
  ServerConnectionTrackerParameters connection_tracker_parameters;
  connection_tracker_parameters.max_bytes_across_all_connections = 100000;
  ServerConnectionTracker connection_tracker{connection_tracker_parameters};
  http::Server server{event_loop, connection_tracker};

  // Don't respond to any requests from clients.
  server.SetRequestHandler([](http::ServerConnectionId, const http::HTTPRequest&) {});

  // And start the server.
  server.StartServer("0.0.0.0", 8003);

  // Then create three clients.
  http::Client client_a{event_loop, "127.0.0.1", 8003, false, "127.0.0.1"};
  http::Client client_b{event_loop, "127.0.0.1", 8003, false, "127.0.0.2"};
  http::Client client_c{event_loop, "127.0.0.1", 8003, false, "127.0.0.3"};

  // Tick the clients and server until they are connected.
  while (client_a.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_b.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // We first send a large request, but just under the limit, from client A.
  {
    std::vector<std::uint8_t> large_message;
    large_message.resize(90000, 'A');
    http::HTTPRequest request;
    request.path = "/client_a";
    request.body = large_message;
    client_a.SendRequest(request, [](auto) {});
  }

  // We then send a large request from client B, but smaller than client A.
  {
    std::vector<std::uint8_t> large_message;
    large_message.resize(50000, 'B');
    http::HTTPRequest request;
    request.path = "/client_b";
    request.body = large_message;
    client_b.SendRequest(request, [](auto) {});
  }

  // And tick the clients and server until one has been disconnected.
  while (!(client_a.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED ||
           client_b.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED)) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_a should have been disconnected, as it was using the most bytes.
  ASSERT_EQ(client_a.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);

  // Then send a very large request from client C, over the limit.
  {
    std::vector<std::uint8_t> large_message;
    large_message.resize(200000, 'C');
    http::HTTPRequest request;
    request.path = "/client_c";
    request.body = large_message;
    client_c.SendRequest(request, [](auto) {});
  }

  // And tick until that client has disconnected.
  while (client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::DISCONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_c should have been disconnected, and client_b should still be alive.
  ASSERT_EQ(client_c.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);
}

TEST(HTTPTest, CloseAllConnectionsFromIPAddress) {
  // Create an event loop.
  event_loop::EventLoop event_loop{"ws"};

  // Create a server.
  ServerConnectionTrackerParameters connection_tracker_parameters;
  connection_tracker_parameters.max_bytes_across_all_connections = 100000;
  ServerConnectionTracker connection_tracker{connection_tracker_parameters};
  http::Server server{event_loop, connection_tracker};

  // Don't respond to any requests from clients.
  server.SetRequestHandler([](http::ServerConnectionId, const http::HTTPRequest&) {});

  // And start the server.
  server.StartServer("0.0.0.0", 8003);

  // Then create three clients, with two addresses.
  http::Client client_a1{event_loop, "127.0.0.1", 8003, false, "127.0.0.1"};
  http::Client client_a2{event_loop, "127.0.0.1", 8003, false, "127.0.0.1"};
  http::Client client_b{event_loop, "127.0.0.1", 8003, false, "127.0.0.2"};

  // Tick the clients and server until they are connected.
  while (client_a1.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_a2.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_b.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  auto send_request = [](http::Client& client, std::size_t request_size) {
    std::vector<std::uint8_t> message;
    message.resize(request_size, 'A');
    http::HTTPRequest request;
    request.path = "/foo";
    request.body = message;
    client.SendRequest(request, [](auto) {});
  };

  send_request(client_a1, 30000);
  send_request(client_a2, 30000);
  send_request(client_b, 50000);

  // And tick the clients and server until one has been disconnected.
  while (!(client_a1.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED ||
           client_a2.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED ||
           client_b.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED)) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // Both of client_a's connections should have been closed, as it was using the most bytes.
  ASSERT_EQ(client_a1.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_a2.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);
}

TEST(HTTPTest, TLSClient) {
  // Connect to a website which accepts https.
  event_loop::EventLoop event_loop{"client"};
  http::SSLClient client{event_loop, "httpbingo.org", 443};

  // Send a request.
  http::HTTPRequest request;
  request.verb = http::HTTPVerb::GET;
  request.path = "/json";
  bool has_response = false;
  client.SendRequest(request, [&](const http::HTTPResponse& response) {
    spdlog::info("Received response: {}", BytesToString(response.body));
    RELEASE_ASSERT(response.status_code == 200);
    has_response = true;
  });

  event_loop.BlockingRunEventLoopUntilTrue([&] { return has_response; });
}

void HTTPRequestParserFuzzer(const std::vector<std::vector<std::uint8_t>>& packets) {
  // Parse the packets of data.
  std::vector<http::HTTPRequest> requests;
  http::HTTPRequestParser parser{
      [&](const http::HTTPRequest& request) { requests.emplace_back(request); }};
  for (const auto& packet : packets) {
    parser.FeedData(packet);
  }
}
FUZZ_TEST(HTTPTest, HTTPRequestParserFuzzer);

void HTTPResponseParserFuzzer(const std::vector<std::vector<std::uint8_t>>& packets) {
  // Parse the packets of data.
  std::vector<http::HTTPResponse> responses;
  http::HTTPResponseParser parser{
      [&](const http::HTTPResponse& response) { responses.emplace_back(response); }};
  for (const auto& packet : packets) {
    parser.FeedData(packet);
  }
}
FUZZ_TEST(HTTPTest, HTTPResponseParserFuzzer);