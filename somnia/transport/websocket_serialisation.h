#pragma once

#include "server_connection_tracker.h"
#include "somnia/event_loop/tcp.h"
#include "somnia/lib/common.h"
#include "somnia/lib/function_view.h"

namespace somnia {
namespace ws {

struct WebsocketSerialisation {
  WebsocketSerialisation(bool is_server);

  std::size_t GetNumPendingBytes() const;
  void SerialiseClientHandshakeRequest(const std::string& ip_address, std::uint16_t port,
                                       const std::string& url_path,
                                       FunctionView<void(ByteSpanConst)> send_output);
  void SerialiseMessage(bool as_text_frame, ByteSpanConst message,
                        FunctionView<void(ByteSpanConst)> send_output);
  void SerialiseCloseMessage(FunctionView<void(ByteSpanConst)> send_output);
  // Returns false if the connection should close. `send_output` should be written to the socket.
  // `on_message` should return false if the connection was closed during the message callback.
  bool ReceiveSocketData(ByteSpanConst packet_data, FunctionView<void(ByteSpanConst)> send_output,
                         FunctionView<bool(ByteSpanConst)> on_message);

private:
  bool is_server;
  std::vector<std::uint8_t> pending_received_data;
  std::vector<std::uint8_t> pending_received_message;
  std::vector<std::uint8_t> pending_sent_data_before_handshake;
  bool receive_has_finished_upgrade = false;
  bool send_has_finished_upgrade = false;

  void SerialiseFrame(int frame_type, ByteSpanConst message, std::vector<std::uint8_t>& output);
  // This will parse the HTTP handshake data into headers. It will stop at the first \r\n\r\n, which
  // must exist. All header names are converted to lower case.
  UnorderedMap<std::string, std::string> ParseReceivedHttpData(ByteSpanConst http_data);
  // Returns false if the connection should close.
  bool ServerHandshakeRespond(const UnorderedMap<std::string, std::string>& request_headers,
                              FunctionView<void(ByteSpanConst)> send_output);
};

}  // namespace ws
}  // namespace somnia