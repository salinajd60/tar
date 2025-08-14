#pragma once

#include "somnia/event_loop/tcp.h"
#include "somnia/lib/common.h"
#include "somnia/lib/function_view.h"
#include "somnia/smash/smash.h"
#include "somnia/transport/websocket_serialisation.h"

namespace somnia {
namespace ws {
namespace detail {

// We store a shared_ptr on each socket which stores if the socket is still alive.
using IsSocketAlive = std::shared_ptr<bool>;

// Each socket stores its alive data as well as a websocket serialisation class, responsible for
// encoding and decoding websocket messages. It also stores the server connection tracker's data for
// this connection.
struct ServerSocketData {
  IsSocketAlive socket_is_alive;
  std::shared_ptr<ServerConnectionTracker::Connection> tracked_connection;
  WebsocketSerialisation websocket_serialisation{true};
};

using Socket = event_loop::TcpSocket<ServerSocketData>;
}  // namespace detail

// This connection ID will be unique for the entire lifetime of the program.
struct ServerConnectionId {
  detail::Socket* socket;
  detail::IsSocketAlive socket_is_alive;
  ServerConnectionTracker::ConnectionId unique_id;

  bool operator==(const ServerConnectionId& other) const {
    return unique_id == other.unique_id;
  }

  static ServerConnectionId FromSocket(detail::Socket& socket) {
    ServerConnectionId server_connection_id;
    server_connection_id.socket = &socket;
    server_connection_id.socket_is_alive = socket.connection_data->socket_is_alive;
    server_connection_id.unique_id = socket.connection_data->tracked_connection->connection_id;
    return server_connection_id;
  }
};

}  // namespace ws
}  // namespace somnia

template <>
struct std::hash<somnia::ws::ServerConnectionId> {
  auto operator()(const somnia::ws::ServerConnectionId& key) const {
    return std::hash<std::uint64_t>{}(key.unique_id);
  }
};

namespace somnia {
namespace ws {
struct Server : event_loop::TcpSocket<detail::ServerSocketData>::Interface {
  using MessageHandler = std::function<void(ServerConnectionId, ByteSpanConst)>;
  using OnOpenHandler = std::function<void(ServerConnectionId)>;
  using OnCloseHandler = std::function<void(ServerConnectionId)>;

  Server(event_loop::EventLoop& event_loop, ServerConnectionTracker& connection_tracker,
         Optional<MonotonicClock::duration> write_flush_interval = std::chrono::milliseconds(5));
  ~Server();

  NON_COPYABLE_OR_MOVABLE(Server);

  // While this server's API is to send and receive byte string messages, this flag controls if we
  // send messages using TEXT or BINARY websocket frames, which can have an impact on some clients.
  // The default is BINARY frames, and this server will still accept either TEXT or BINARY frames
  // regardless of this flag.
  void EnableTextFrames(bool text_frames);
  void SetMessageHandler(MessageHandler handler);
  void SetOnOpenHandler(OnOpenHandler handler);
  void SetOnCloseHandler(OnCloseHandler handler);
  void StartServer(const std::string& listen_hostname, std::uint16_t port);
  void SendMessage(const ServerConnectionId& connection_id, ByteSpanConst message);
  void CloseConnection(const ServerConnectionId& connection_id);

private:
  ServerConnectionTracker& connection_tracker;
  Optional<MonotonicClock::duration> write_flush_interval;
  UnorderedMap<ServerConnectionId, std::vector<std::uint8_t>> buffered_writes;
  bool use_text_frames = false;
  MessageHandler on_message;
  OnOpenHandler on_open;
  OnCloseHandler on_close;
  std::unique_ptr<event_loop::TcpServer<detail::ServerSocketData>> server;
  std::unique_ptr<event_loop::Timer> flush_timer;

  std::uint64_t
  GetNumBytesUsedForConnection(event_loop::TcpSocket<detail::ServerSocketData>& socket) const;
  void WriteDataToSocket(const ServerConnectionId& connection_id, ByteSpanConst data);
  void FlushBufferedWrites();
  virtual bool OnSocketConnected(event_loop::TcpSocket<detail::ServerSocketData>& socket) override;
  virtual void
  OnSocketFailedToConnect(event_loop::TcpSocket<detail::ServerSocketData>& socket) override;
  virtual void OnSocketClosed(event_loop::TcpSocket<detail::ServerSocketData>& socket) override;
  virtual void OnSocketReceiveData(event_loop::TcpSocket<detail::ServerSocketData>& socket,
                                   ByteSpanConst data) override;
};

}  // namespace ws
}  // namespace somnia