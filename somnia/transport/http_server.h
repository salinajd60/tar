#pragma once

#include "http_parser.h"
#include "somnia/event_loop/tcp.h"
#include "somnia/lib/common.h"
#include "somnia/lib/function_view.h"
#include "somnia/smash/smash.h"

namespace somnia {
namespace http {
namespace detail {
// We store a shared_ptr on each socket which stores if the socket is still alive.
using IsSocketAlive = std::shared_ptr<bool>;

// Each socket stores its alive data as well as an HTTP serialisation and parsing class, responsible
// for encoding and decoding HTTP messages.
struct ServerSocketData {
  IsSocketAlive socket_is_alive;
  std::shared_ptr<ServerConnectionTracker::Connection> tracked_connection;
  std::shared_ptr<HTTPRequestParser> request_parser;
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
}  // namespace http
}  // namespace somnia

template <>
struct std::hash<somnia::http::ServerConnectionId> {
  auto operator()(const somnia::http::ServerConnectionId& key) const {
    return std::hash<std::uint64_t>{}(key.unique_id);
  }
};

namespace somnia {
namespace http {
struct Server : event_loop::TcpSocket<detail::ServerSocketData>::Interface {
  using RequestHandler = std::function<void(ServerConnectionId, const HTTPRequest&)>;
  using OnOpenHandler = std::function<void(ServerConnectionId)>;
  using OnCloseHandler = std::function<void(ServerConnectionId)>;

  Server(event_loop::EventLoop& event_loop, ServerConnectionTracker& connection_tracker);
  ~Server();

  NON_COPYABLE_OR_MOVABLE(Server);

  void SetRequestHandler(RequestHandler handler);
  void SetOnOpenHandler(OnOpenHandler handler);
  void SetOnCloseHandler(OnCloseHandler handler);
  void StartServer(const std::string& listen_hostname, std::uint16_t port);
  void StopServer();
  // It is the caller's responsibility to ensure that these are in the exact order that the request
  // handler was fired for this connection.
  void SendResponse(const ServerConnectionId& connection_id, const HTTPResponse& response);
  void CloseConnection(const ServerConnectionId& connection_id);

private:
  ServerConnectionTracker& connection_tracker;
  RequestHandler on_request;
  OnOpenHandler on_open;
  OnCloseHandler on_close;
  std::unique_ptr<event_loop::TcpServer<detail::ServerSocketData>> server;

  std::uint64_t
  GetNumBytesUsedForConnection(const event_loop::TcpSocket<detail::ServerSocketData>& socket) const;
  virtual bool OnSocketConnected(event_loop::TcpSocket<detail::ServerSocketData>& socket) override;
  virtual void
  OnSocketFailedToConnect(event_loop::TcpSocket<detail::ServerSocketData>& socket) override;
  virtual void OnSocketClosed(event_loop::TcpSocket<detail::ServerSocketData>& socket) override;
  virtual void OnSocketReceiveData(event_loop::TcpSocket<detail::ServerSocketData>& socket,
                                   ByteSpanConst data) override;
};

}  // namespace http
}  // namespace somnia