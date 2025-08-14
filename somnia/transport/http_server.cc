#include "somnia/transport/http_server.h"

namespace somnia {
namespace http {

Server::Server(event_loop::EventLoop& event_loop, ServerConnectionTracker& connection_tracker)
: connection_tracker{connection_tracker} {
  // Create the TcpServer.
  server = std::make_unique<event_loop::TcpServer<detail::ServerSocketData>>(event_loop, *this);
}

Server::~Server() = default;

void Server::SetRequestHandler(RequestHandler handler) {
  RELEASE_ASSERT(!on_request);
  on_request = std::move(handler);
}

void Server::SetOnOpenHandler(OnOpenHandler handler) {
  RELEASE_ASSERT(!on_open);
  on_open = std::move(handler);
}

void Server::SetOnCloseHandler(OnCloseHandler handler) {
  RELEASE_ASSERT(!on_close);
  on_close = handler;
}

void Server::StartServer(const std::string& listen_hostname, std::uint16_t port) {
  spdlog::debug("Starting server on port {}", port);
  RELEASE_ASSERT(server->StartServer(listen_hostname, port) && "failed to start http server");
}

void Server::StopServer() {
  server->Close();
}

void Server::SendResponse(const ServerConnectionId& connection_id, const HTTPResponse& response) {
  if (!*connection_id.socket_is_alive) {
    // This socket has been closed.
    return;
  }

  // Serialise the response.
  std::vector<std::uint8_t> serialised_response = response.Serialise();

  // Then calculate the amount of bytes we are using on this socket.
  std::uint64_t bytes_used_by_socket = GetNumBytesUsedForConnection(*connection_id.socket);

  // Try and mark this number of bytes in the tracked connection, including this response.
  if (!connection_id.socket->connection_data->tracked_connection->TrySetNumBytesUsedByConnection(
          bytes_used_by_socket + serialised_response.size())) {
    // Using this many bytes has caused this connection to be killed. Return, doing nothing, as the
    // socket has now been closed.
    return;
  }

  // Then send the response to the socket.
  connection_id.socket->Write(std::move(serialised_response));
}

void Server::CloseConnection(const ServerConnectionId& connection_id) {
  if (!*connection_id.socket_is_alive) {
    // This socket has been closed.
    return;
  }

  connection_id.socket->Close();
}

std::uint64_t Server::GetNumBytesUsedForConnection(
    const event_loop::TcpSocket<detail::ServerSocketData>& socket) const {
  // The http server sends its data straight to the socket, so the socket is the only source of
  // memory in the write flow. Also include any pending bytes in the request parser, representing
  // the read flow.
  return socket.GetNumBytesInWriteQueue() +
      socket.connection_data->request_parser->NumPendingBytes();
}

bool Server::OnSocketConnected(event_loop::TcpSocket<detail::ServerSocketData>& socket) {
  // Try and open a connection using the server connection tracker.
  std::shared_ptr<ServerConnectionTracker::Connection> tracked_connection =
      connection_tracker.TryAddConnection(socket.GetRemoteAddress(false), [socket_ptr = &socket] {
        // We have been asked to close this socket, as it is using too much memory. We are
        // guaranteed that the socket memory is still alive, as
        // `connection_tracker.ConnectionClosed` has not been called on it yet.
        socket_ptr->Close();
      });

  if (!tracked_connection) {
    // We could not add this connection, as there are too many open connections. Reject the socket.
    return false;
  }

  // Set this socket's socket data, using the tracked connection.
  socket.connection_data = std::make_unique<detail::ServerSocketData>();
  socket.connection_data->tracked_connection = std::move(tracked_connection);

  // And mark the socket as alive.
  socket.connection_data->socket_is_alive = std::make_shared<bool>(true);

  // Create a socket ID for this connection.
  ServerConnectionId connection_id = ServerConnectionId::FromSocket(socket);

  // Listen for requests.
  socket.connection_data->request_parser =
      std::make_shared<HTTPRequestParser>([this, connection_id](const HTTPRequest& request) {
        // Forward the request.
        on_request(connection_id, request);
      });

  spdlog::debug("[{}] HTTP server socket connection {}", connection_id.unique_id,
                socket.GetRemoteAddress());

  if (on_open) {
    // And notify that it was opened.
    on_open(std::move(connection_id));
  }
  return true;
}

void Server::OnSocketFailedToConnect(event_loop::TcpSocket<detail::ServerSocketData>& socket) {}

void Server::OnSocketClosed(event_loop::TcpSocket<detail::ServerSocketData>& socket) {
  // Mark that the socket has closed.
  DEBUG_ASSERT(socket.connection_data);
  *socket.connection_data->socket_is_alive = false;

  // Create a socket ID for this connection.
  ServerConnectionId connection_id = ServerConnectionId::FromSocket(socket);

  // Tell the server connection tracker that this connection has been closed.
  connection_tracker.ConnectionClosed(std::move(socket.connection_data->tracked_connection));

  if (on_close) {
    // And notify that it was closed.
    on_close(std::move(connection_id));
  }
}

void Server::OnSocketReceiveData(event_loop::TcpSocket<detail::ServerSocketData>& socket,
                                 ByteSpanConst data) {
  // Feeding this data may cause the connection to be closed, meaning the parser itself would get
  // destroyed. We stop this by copying the request parser's shared pointer for the period of this
  // method.
  auto request_parser_shared_pointer = socket.connection_data->request_parser;

  // Then calculate the amount of bytes we are using on this socket.
  std::uint64_t bytes_used_by_socket = GetNumBytesUsedForConnection(socket);

  // Try and mark this number of bytes in the tracked connection, including this received data.
  if (!socket.connection_data->tracked_connection->TrySetNumBytesUsedByConnection(
          bytes_used_by_socket + data.size())) {
    // Using this many bytes has caused this connection to be killed. Return, doing nothing, as the
    // socket has now been closed.
    return;
  }

  // Feed the received data to the socket's http parser.
  if (!socket.connection_data->request_parser->FeedData(data)) {
    // Close this connection.
    socket.Close();
  }
}

}  // namespace http
}  // namespace somnia