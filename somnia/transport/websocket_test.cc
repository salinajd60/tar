#include "fuzztest/fuzztest.h"
#include "somnia/transport/websocket_client.h"
#include "somnia/transport/websocket_server.h"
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

TEST(WebsocketTest, Websocket) {
  // We run the test until the server and the clients have received at least ten messages each.
  std::atomic<std::size_t> num_messages_received_by_server = 0;
  std::atomic<std::size_t> num_messages_received_by_clients = 0;
  std::atomic_bool test_still_running = true;

  // Create the server.
  std::thread server_thread([&] {
    event_loop::EventLoop event_loop{"server"};
    ServerConnectionTracker connection_tracker{{}};
    ws::Server server{event_loop, connection_tracker};
    server.SetOnOpenHandler([&](auto connection_id) {
      spdlog::info("server received connection");
      server.SendMessage(connection_id, StringViewToByteSpan("server_startup_message"));
    });
    server.SetMessageHandler([&](auto connection_id, ByteSpanConst message) {
      spdlog::info("server received message: {}", ByteSpanToStringView(message));
      server.SendMessage(connection_id, message);
      num_messages_received_by_server++;

      if (num_messages_received_by_server >= 10 && num_messages_received_by_clients >= 10) {
        // Finish the test.
        test_still_running = false;
      }
    });
    server.StartServer("0.0.0.0", 8002);
    ASSERT_TRUE(event_loop.BlockingRunEventLoopUntilTrueWithTimeout(
        std::chrono::seconds(10), [&]() { return !test_still_running; }));
  });

  // Create the clients.
  std::vector<std::thread> client_threads;
  for (std::size_t i = 0; i < 1; i++) {
    client_threads.emplace_back([&] {
      std::this_thread::sleep_for(std::chrono::seconds(1));
      event_loop::EventLoop event_loop{"client"};
      ws::Client client{event_loop, "127.0.0.1:8002"};
      client.SendMessage(StringViewToByteSpan("client_startup_message"));
      client.SetMessageHandler([&](ByteSpanConst message) {
        spdlog::info("client received message: {}", ByteSpanToStringView(message));
        num_messages_received_by_clients++;
      });

      event_loop.SetRepeatedTimer(std::chrono::milliseconds(100),
                                  [&]() { client.SendMessage(StringViewToByteSpan("hello")); });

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

TEST(WebsocketTest, TooManyConnections) {
  // Create an event loop.
  event_loop::EventLoop event_loop{"ws"};

  // Create a binary server.
  ServerConnectionTrackerParameters connection_tracker_parameters;
  connection_tracker_parameters.max_connections = 2;
  ServerConnectionTracker connection_tracker{connection_tracker_parameters};
  ws::Server server{event_loop, connection_tracker};

  // And start the server.
  server.StartServer("0.0.0.0", 8100);

  // Then create three clients, only starting each one after the other one has connected.
  ws::Client client_a{event_loop, "127.0.0.1:8100"};
  client_a.SetMessageHandler([](auto) {});
  while (client_a.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  ws::Client client_b{event_loop, "127.0.0.1:8100"};
  client_b.SetMessageHandler([](auto) {});
  while (client_b.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  ws::Client client_c{event_loop, "127.0.0.1:8100"};
  client_c.SetMessageHandler([](auto) {});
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

TEST(WebsocketTest, TooBigConnection) {
  // Create an event loop.
  event_loop::EventLoop event_loop{"ws"};

  // Create a binary server.
  ServerConnectionTrackerParameters connection_tracker_parameters;
  connection_tracker_parameters.max_bytes_across_all_connections = 100000;
  ServerConnectionTracker connection_tracker{connection_tracker_parameters};

  // Configure the server to have an enormous flush interval, so that the write data is kept in
  // memory during this test.
  ws::Server server{event_loop, connection_tracker, std::chrono::minutes(10)};

  // And listen to messages from the clients.
  server.SetMessageHandler([&server](ws::ServerConnectionId connection_id, ByteSpanConst message) {
    if (BytesToString(message) == "client_a") {
      // We first send a large message, but just under the limit, from client A.
      std::vector<std::uint8_t> large_message;
      large_message.resize(90000, 'A');
      server.SendMessage(connection_id, large_message);
    } else if (BytesToString(message) == "client_b") {
      // We send a large message to client B, but smaller than client A.
      std::vector<std::uint8_t> large_message;
      large_message.resize(50000, 'B');
      server.SendMessage(connection_id, large_message);
    } else {
      // We send a very large message to client C, over the limit.
      std::vector<std::uint8_t> large_message;
      large_message.resize(200000, 'C');
      server.SendMessage(connection_id, large_message);
    }
  });

  // And start the server.
  server.StartServer("0.0.0.0", 8100);

  // Then create three clients from three different IP addresses.
  ws::Client client_a{event_loop, "127.0.0.1:8100", std::chrono::milliseconds(5), "127.0.0.1"};
  ws::Client client_b{event_loop, "127.0.0.1:8100", std::chrono::milliseconds(5), "127.0.0.2"};
  ws::Client client_c{event_loop, "127.0.0.1:8100", std::chrono::milliseconds(5), "127.0.0.3"};
  client_a.SetMessageHandler([](auto) {});
  client_b.SetMessageHandler([](auto) {});
  client_c.SetMessageHandler([](auto) {});

  // Tick the clients and server until they are connected.
  while (client_a.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_b.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // And send an identifying message from the first two clients.
  client_a.SendMessage(StringToBytes("client_a"));
  client_b.SendMessage(StringToBytes("client_b"));

  // And tick the clients and server until one has been disconnected.
  while (!(client_a.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED ||
           client_b.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED)) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_a should have been disconnected, as it was using the most bytes.
  ASSERT_EQ(client_a.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);

  // Then send an identifying message from client_c.
  client_c.SendMessage(StringToBytes("client_c"));

  // And tick until that client has disconnected.
  while (client_c.GetConnectionStatus() != event_loop::TcpConnectionStatus::DISCONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // client_c should have been disconnected, and client_b should still be alive.
  ASSERT_EQ(client_c.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);
}

TEST(WebsocketTest, CloseAllConnectionsFromIPAddress) {
  // Create an event loop.
  event_loop::EventLoop event_loop{"ws"};

  // Create a binary server.
  ServerConnectionTrackerParameters connection_tracker_parameters;
  connection_tracker_parameters.max_bytes_across_all_connections = 100000;
  ServerConnectionTracker connection_tracker{connection_tracker_parameters};

  // Configure the server to have an enormous flush interval, so that the write data is kept in
  // memory during this test.
  ws::Server server{event_loop, connection_tracker, std::chrono::minutes(10)};

  // And listen to messages from the clients.
  server.SetMessageHandler([&server](ws::ServerConnectionId connection_id, ByteSpanConst message) {
    if (BytesToString(message) == "client_a1") {
      std::vector<std::uint8_t> large_message;
      large_message.resize(30000, '1');
      server.SendMessage(connection_id, large_message);
    } else if (BytesToString(message) == "client_a2") {
      std::vector<std::uint8_t> large_message;
      large_message.resize(30000, '2');
      server.SendMessage(connection_id, large_message);
    } else {
      std::vector<std::uint8_t> large_message;
      large_message.resize(50000, 'B');
      server.SendMessage(connection_id, large_message);
    }
  });

  // And start the server.
  server.StartServer("0.0.0.0", 8100);

  // Then create three clients from two IP addresses.
  ws::Client client_a1{event_loop, "127.0.0.1:8100", std::chrono::milliseconds(5), "127.0.0.1"};
  ws::Client client_a2{event_loop, "127.0.0.1:8100", std::chrono::milliseconds(5), "127.0.0.1"};
  ws::Client client_b{event_loop, "127.0.0.1:8100", std::chrono::milliseconds(5), "127.0.0.2"};
  client_a1.SetMessageHandler([](auto) {});
  client_a2.SetMessageHandler([](auto) {});
  client_b.SetMessageHandler([](auto) {});

  // Tick the clients and server until they are connected.
  while (client_a1.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_a2.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED ||
         client_b.GetConnectionStatus() != event_loop::TcpConnectionStatus::CONNECTED) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // Send identifying messages from the clients.
  client_a1.SendMessage(StringToBytes("client_a1"));
  client_a2.SendMessage(StringToBytes("client_a2"));
  client_b.SendMessage(StringToBytes("client_b"));

  // Tick the clients and server until at least one has been disconnected.
  while (!(client_a1.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED ||
           client_a2.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED ||
           client_b.GetConnectionStatus() == event_loop::TcpConnectionStatus::DISCONNECTED)) {
    event_loop.NonBlockingRunSingleIteration();
  }

  // Both of client_a's connections should have been disconnected, as it was using the most bytes.
  ASSERT_EQ(client_a1.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_a2.GetConnectionStatus(), event_loop::TcpConnectionStatus::DISCONNECTED);
  ASSERT_EQ(client_b.GetConnectionStatus(), event_loop::TcpConnectionStatus::CONNECTED);
}

void WebsocketServerReceiveFuzzer(const std::vector<std::vector<std::uint8_t>>& packets,
                                  std::size_t num_packets_before_close) {
  ws::WebsocketSerialisation serialiser{true};
  for (std::size_t i = 0; i < packets.size(); i++) {
    serialiser.ReceiveSocketData(
        packets[i], [](auto) {}, [&](auto) { return i < num_packets_before_close; });
  }
}
FUZZ_TEST(WebsocketTest, WebsocketServerReceiveFuzzer);

void WebsocketClientReceiveFuzzer(const std::vector<std::vector<std::uint8_t>>& packets,
                                  std::size_t num_packets_before_close) {
  ws::WebsocketSerialisation serialiser{false};
  for (std::size_t i = 0; i < packets.size(); i++) {
    serialiser.ReceiveSocketData(
        packets[i], [](auto) {}, [&](auto) { return i < num_packets_before_close; });
  }
}
FUZZ_TEST(WebsocketTest, WebsocketClientReceiveFuzzer);