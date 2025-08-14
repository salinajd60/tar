#include "somnia/transport/websocket_server.h"

namespace somnia {
namespace ws {

Server::Server(event_loop::EventLoop& event_loop, ServerConnectionTracker& connection_tracker,
               Optional<MonotonicClock::duration> write_flush_interval)
: connection_tracker{connection_tracker}, write_flush_interval{write_flush_interval} {
  // Create the TcpServer.
  server = std::make_unique<event_loop::TcpServer<detail::ServerSocketData>>(event_loop, *this);

  // Start a timer to flush the writes.
  if (write_flush_interval) {
    flush_timer = event_loop::Timer::CreateRepeatedTimer(event_loop, *write_flush_interval,
                                                         [this] { FlushBufferedWrites(); });
  }
}

Server::~Server() = default;

void Server::EnableTextFrames(bool text_frames) {
  use_text_frames = text_frames;
}

void Server::SetMessageHandler(MessageHandler handler) {
  RELEASE_ASSERT(!on_message);
  on_message = std::move(handler);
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
  spdlog::debug("Starting websocket server on {} port {}", listen_hostname, port);
  RELEASE_ASSERT(server->StartServer(listen_hostname, port) && "failed to start websocket server");
}

void Server::SendMessage(const ServerConnectionId& connection_id, ByteSpanConst message) {
  if (!*connection_id.socket_is_alive) {
    // This socket has been closed.
    return;
  }

  // Then calculate the amount of bytes we are using on this socket.
  std::uint64_t bytes_used_by_socket = GetNumBytesUsedForConnection(*connection_id.socket);

  // Try and mark this number of bytes in the tracked connection, including this message.
  if (!connection_id.socket->connection_data->tracked_connection->TrySetNumBytesUsedByConnection(
          bytes_used_by_socket + message.size())) {
    // Using this many bytes has caused this connection to be killed. Return, doing nothing, as the
    // socket has now been closed.
    return;
  }

  // Serialise the message.
  connection_id.socket->connection_data->websocket_serialisation.SerialiseMessage(
      use_text_frames, message,
      [&](ByteSpanConst data) { WriteDataToSocket(connection_id, data); });
}

void Server::CloseConnection(const ServerConnectionId& connection_id) {
  if (!*connection_id.socket_is_alive) {
    // This socket has been closed.
    return;
  }

  connection_id.socket->Close();
}

std::uint64_t Server::GetNumBytesUsedForConnection(
    event_loop::TcpSocket<detail::ServerSocketData>& socket) const {
  std::uint64_t num_bytes = 0;

  // Add the bytes used by the socket itself.
  num_bytes += socket.GetNumBytesInWriteQueue();

  // Add the bytes pending in the websocket serialiser.
  num_bytes += socket.connection_data->websocket_serialisation.GetNumPendingBytes();

  if (write_flush_interval) {
    // Add the bytes in the pending write buffer.
    auto write_buffer_it = buffered_writes.find(ServerConnectionId::FromSocket(socket));
    if (write_buffer_it != buffered_writes.end()) {
      num_bytes += write_buffer_it->second.size();
    }
  }

  return num_bytes;
}

void Server::WriteDataToSocket(const ServerConnectionId& connection_id, ByteSpanConst data) {
  DEBUG_ASSERT(*connection_id.socket_is_alive);

  if (write_flush_interval) {
    // We are buffering the writes. Get or create a write buffer for this connection.
    auto& write_buffer = buffered_writes[connection_id];

    // And add the data.
    write_buffer.insert(write_buffer.end(), data.begin(), data.end());
  } else {
    // We are not buffering the writes. Write straight to the socket.
    connection_id.socket->Write({data.begin(), data.end()});
  }
}

void Server::FlushBufferedWrites() {
  // Go through each write buffer, and flush the data into the underlying sockets.
  for (auto& [connection_id, write_buffer] : buffered_writes) {
    if (!*connection_id.socket_is_alive) {
      // This connection has been dropped.
      continue;
    }

    connection_id.socket->Write(std::move(write_buffer));
  }
  buffered_writes.clear();
}

bool Server::OnSocketConnected(event_loop::TcpSocket<detail::ServerSocketData>& socket) {
  // Try and open a connection using the server connection tracker.
  auto tracked_connection =
      connection_tracker.TryAddConnection(socket.GetRemoteAddress(false), [socket_ptr = &socket] {
        // We have been asked to close this socket, as it is using too much memory. We are
        // guaranteed that the socket memory is still alive, as
        // `connection_tracker.ConnectionClosed` has not been called on it yet.
        socket_ptr->Close();
      });

  if (!tracked_connection) {
    // We could not add this connection, as there are too many open connections. Reject the
    // connection.
    return false;
  }

  // Set this socket's socket data.
  socket.connection_data = std::make_unique<detail::ServerSocketData>();
  socket.connection_data->tracked_connection = std::move(tracked_connection);

  // And mark the socket as alive.
  socket.connection_data->socket_is_alive = std::make_shared<bool>(true);

  if (on_open) {
    // Notify that it was opened.
    on_open(ServerConnectionId::FromSocket(socket));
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

  // Remove the buffered write, if it exists.
  buffered_writes.erase(connection_id);

  if (on_close) {
    // And notify that it was closed.
    on_close(std::move(connection_id));
  }
}

void Server::OnSocketReceiveData(event_loop::TcpSocket<detail::ServerSocketData>& socket,
                                 ByteSpanConst data) {
  // Calculate the amount of bytes we are using on this socket.
  std::uint64_t bytes_used_by_socket = GetNumBytesUsedForConnection(socket);

  // Try and mark this number of bytes in the tracked connection, including this data.
  if (!socket.connection_data->tracked_connection->TrySetNumBytesUsedByConnection(
          bytes_used_by_socket + data.size())) {
    // Using this many bytes has caused this connection to be killed. Return, doing nothing, as the
    // socket has now been closed.
    return;
  }

  // Feed the received data to the socket's websocket serialisation data.
  auto socket_is_alive = socket.connection_data->socket_is_alive;
  bool stay_open = socket.connection_data->websocket_serialisation.ReceiveSocketData(
      data,
      [&](ByteSpanConst data_to_write) {
        WriteDataToSocket(ServerConnectionId::FromSocket(socket), data_to_write);
      },
      [&](ByteSpanConst message) {
        // Process the message.
        on_message(ServerConnectionId::FromSocket(socket), message);

        // Processing this message may have ended up closing this socket, so we keep the
        // `socket_is_alive` shared pointer around to detect if this happens, and stop deserialising
        // if thats the case.
        if (!*socket_is_alive) {
          // This socket has been closed.
          return false;
        }
        return true;
      });

  if (!stay_open && *socket_is_alive) {
    socket.Close();
    return;
  }
}

}  // namespace ws
}  // namespace somnia