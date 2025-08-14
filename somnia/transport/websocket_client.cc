#include "somnia/transport/websocket_client.h"

namespace somnia {
namespace ws {

Client::Client(event_loop::EventLoop& event_loop, const std::string& url,
               Optional<MonotonicClock::duration> write_flush_interval,
               const Optional<std::string>& local_address) {
  // Parse the URL.
  std::string protocol;
  std::string hostname;
  std::uint16_t port;
  std::string path;
  ParseURL(url, protocol, hostname, port, path);

  // Create the TCP client, which will connect to the hostname and port.
  tcp_client = std::make_unique<TcpClient>(event_loop, *this, hostname, port, local_address);

  // Send the WebSocket handshake HTTP request. This will be buffered up until the client is
  // connected.
  websocket_serialisation.SerialiseClientHandshakeRequest(
      hostname, port, path, [&](ByteSpanConst data) { WriteDataToSocket(data); });

  // Start a timer to flush the writes.
  if (write_flush_interval) {
    flush_timer = event_loop::Timer::CreateRepeatedTimer(event_loop, *write_flush_interval,
                                                         [this] { FlushBufferedWrites(); });
  }
}

Client::~Client() = default;

void Client::EnableTextFrames(bool text_frames) {
  use_text_frames = text_frames;
}

event_loop::TcpConnectionStatus Client::GetConnectionStatus() const {
  return tcp_client->GetConnectionStatus();
}

void Client::SetMessageHandler(MessageHandler message_handler) {
  on_message = std::move(message_handler);
}

void Client::SendMessage(ByteSpanConst message) {
  websocket_serialisation.SerialiseMessage(use_text_frames, message,
                                           [&](ByteSpanConst data) { WriteDataToSocket(data); });
}

void Client::Close() {
  // Send the close frame.
  websocket_serialisation.SerialiseCloseMessage(
      [&](ByteSpanConst data) { WriteDataToSocket(data); });

  // And then close the socket.
  tcp_client->Close();
}

void Client::WriteDataToSocket(ByteSpanConst data) {
  if (write_flush_interval) {
    // We are buffering the writes. Add the data.
    write_buffer.insert(write_buffer.end(), data.begin(), data.end());
  } else {
    // We are not buffering the writes. Write straight to the TCP client.
    tcp_client->Write({data.begin(), data.end()});
  }
}

void Client::FlushBufferedWrites() {
  if (!write_buffer.empty()) {
    tcp_client->Write(std::move(write_buffer));
    write_buffer.clear();
  }
}

void Client::OnClientConnected(TcpClient& client) {}

void Client::OnClientClosed(TcpClient& client) {}

void Client::OnClientReceiveData(TcpClient& client, ByteSpanConst packet_data) {
  DEBUG_ASSERT(on_message);
  bool stay_open = websocket_serialisation.ReceiveSocketData(
      packet_data, [&](ByteSpanConst data) { WriteDataToSocket(data); },
      [this](ByteSpanConst message) {
        on_message(message);
        return true;
      });

  if (!stay_open) {
    Close();
  }
}

}  // namespace ws
}  // namespace somnia