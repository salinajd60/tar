#include "somnia/transport/websocket_serialisation.h"

#include "somnia/lib/base64.h"

namespace somnia {
namespace ws {

// This is a raw websocket over TCP implementation, adapted from
// https://github.com/dhbaird/easywsclient/blob/master/easywsclient.cpp.
namespace detail {
// http://tools.ietf.org/html/rfc6455#section-5.2  Base Framing Protocol
//
//  0                   1                   2                   3
//  0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
// +-+-+-+-+-------+-+-------------+-------------------------------+
// |F|R|R|R| opcode|M| Payload len |    Extended payload length    |
// |I|S|S|S|  (4)  |A|     (7)     |             (16/64)           |
// |N|V|V|V|       |S|             |   (if payload len==126/127)   |
// | |1|2|3|       |K|             |                               |
// +-+-+-+-+-------+-+-------------+ - - - - - - - - - - - - - - - +
// |     Extended payload length continued, if payload len == 127  |
// + - - - - - - - - - - - - - - - +-------------------------------+
// |                               |Masking-key, if MASK set to 1  |
// +-------------------------------+-------------------------------+
// | Masking-key (continued)       |          Payload Data         |
// +-------------------------------- - - - - - - - - - - - - - - - +
// :                     Payload Data continued ...                :
// + - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - +
// |                     Payload Data continued ...                |
// +---------------------------------------------------------------+
struct WebsocketHeader {
  unsigned header_size;
  bool fin;
  bool mask;
  enum OpcodeType {
    CONTINUATION = 0x0,
    TEXT_FRAME = 0x1,
    BINARY_FRAME = 0x2,
    CLOSE = 8,
    PING = 9,
    PONG = 0xa,
  } opcode;
  int N0;
  uint64_t N;
  uint8_t masking_key[4];
};

// We use the WebSocket XOR mask.
static constexpr bool kUseMask = false;
}  // namespace detail

WebsocketSerialisation::WebsocketSerialisation(bool is_server) : is_server{is_server} {}

std::size_t WebsocketSerialisation::GetNumPendingBytes() const {
  return pending_sent_data_before_handshake.size() + pending_received_data.size() +
      pending_received_message.size();
}

void WebsocketSerialisation::SerialiseClientHandshakeRequest(
    const std::string& ip_address, std::uint16_t port, const std::string& url_path,
    FunctionView<void(ByteSpanConst)> send_output) {
  // Send the WebSocket handshake HTTP request.
  static thread_local std::string message;
  message.clear();
  message += "GET " + url_path + " HTTP/1.1\r\n";
  message += "Host: " + ip_address + ":" + std::to_string(port) + "\r\n";
  message += "Upgrade: websocket\r\n";
  message += "Connection: Upgrade\r\n";
  message += "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n";
  message += "Sec-WebSocket-Version: 13\r\n";
  message += "\r\n";
  send_output(StringViewToByteSpan(message));

  send_has_finished_upgrade = true;
  // Send any data we had buffered until the handshake was complete.
  send_output(pending_sent_data_before_handshake);
  pending_sent_data_before_handshake.clear();
  pending_sent_data_before_handshake.shrink_to_fit();
}

void WebsocketSerialisation::SerialiseMessage(bool as_text_frame, ByteSpanConst message,
                                              FunctionView<void(ByteSpanConst)> send_output) {
  static thread_local std::vector<std::uint8_t> output;
  SerialiseFrame(as_text_frame ? detail::WebsocketHeader::TEXT_FRAME
                               : detail::WebsocketHeader::BINARY_FRAME,
                 message, output);

  if (!send_has_finished_upgrade) {
    // We have not sent our HTTP upgrade yet. Buffer the message into our pending send data instead
    // of sending it.
    pending_sent_data_before_handshake.insert(pending_sent_data_before_handshake.end(),
                                              output.begin(), output.end());
  } else {
    // Send the message.
    send_output(output);
  }
}

void WebsocketSerialisation::SerialiseCloseMessage(FunctionView<void(ByteSpanConst)> send_output) {
  static const std::array<std::uint8_t, 6> frame = {0x88, 0x80, 0x00, 0x00, 0x00, 0x00};
  send_output(frame);
}

bool WebsocketSerialisation::ReceiveSocketData(ByteSpanConst packet_data,
                                               FunctionView<void(ByteSpanConst)> send_output,
                                               FunctionView<bool(ByteSpanConst)> on_message) {
  // Add this data to our pending received data.
  pending_received_data.insert(pending_received_data.end(), packet_data.begin(), packet_data.end());

  // And then try and process as much as we can.
  std::size_t bytes_consumed = 0;
  while (bytes_consumed < pending_received_data.size()) {
    // Peek the frame data.
    ByteSpanConst frame_data(&pending_received_data[bytes_consumed],
                             pending_received_data.size() - bytes_consumed);

    if (!receive_has_finished_upgrade) {
      // We have still not finished our HTTP handshake. Try and complete this by receiving until our
      // first \r\n\r\n, which marks the end.
      for (std::size_t i = 0; i + 3 < frame_data.size(); i++) {
        if (frame_data[i] == '\r' && frame_data[i + 1] == '\n' && frame_data[i + 2] == '\r' &&
            frame_data[i + 3] == '\n') {
          // We have reached the end of our HTTP headers. The remaining data is websocket frames.
          if (is_server) {
            // The server has now received the client's upgrade request. Respond.
            UnorderedMap<std::string, std::string> headers = ParseReceivedHttpData(frame_data);
            if (!ServerHandshakeRespond(headers, send_output)) {
              // The handshake was invalid. Close the connection.
              return false;
            }
          }

          // The handshake succeeded, finish the upgrade.
          receive_has_finished_upgrade = true;
          bytes_consumed += i + 4;
          break;
        }
      }

      if (!receive_has_finished_upgrade) {
        // We have not reached the end of the headers yet.
        break;
      } else {
        // We finished the upgrade. Continue to the next frame.
        continue;
      }
    }

    detail::WebsocketHeader header;
    if (frame_data.size() < 2) {
      // We need at least two bytes.
      break;
    }

    header.fin = (frame_data[0] & 0x80) == 0x80;
    header.opcode = static_cast<detail::WebsocketHeader::OpcodeType>(frame_data[0] & 0x0F);
    header.mask = (frame_data[1] & 0x80) == 0x80;
    header.N0 = (frame_data[1] & 0x7F);
    header.header_size =
        2 + (header.N0 == 126 ? 2 : 0) + (header.N0 == 127 ? 8 : 0) + (header.mask ? 4 : 0);
    if (frame_data.size() < header.header_size) {
      // We don't have enough data for the header.
      break;
    }

    int mask_offset = 0;
    if (header.N0 < 126) {
      header.N = header.N0;
      mask_offset = 2;
    } else if (header.N0 == 126) {
      header.N = 0;
      header.N |= ((uint64_t)frame_data[2]) << 8;
      header.N |= ((uint64_t)frame_data[3]) << 0;
      mask_offset = 4;
    } else if (header.N0 == 127) {
      header.N = 0;
      header.N |= ((uint64_t)frame_data[2]) << 56;
      header.N |= ((uint64_t)frame_data[3]) << 48;
      header.N |= ((uint64_t)frame_data[4]) << 40;
      header.N |= ((uint64_t)frame_data[5]) << 32;
      header.N |= ((uint64_t)frame_data[6]) << 24;
      header.N |= ((uint64_t)frame_data[7]) << 16;
      header.N |= ((uint64_t)frame_data[8]) << 8;
      header.N |= ((uint64_t)frame_data[9]) << 0;
      mask_offset = 10;
      if (header.N & 0x8000000000000000ull) {
        // https://tools.ietf.org/html/rfc6455 writes the "the most
        // significant bit MUST be 0."
        //
        // We can't drop the frame, because (1) we don't we don't
        // know how much data to skip over to find the next header,
        // and (2) this would be an impractically long length, even
        // if it were valid. So just close() and return immediately
        // for now.
        spdlog::warn("Client websocket frame has invalid frame length. Closing.");
        return false;
      }
    }
    if (header.mask) {
      header.masking_key[0] = ((uint8_t)frame_data[mask_offset + 0]) << 0;
      header.masking_key[1] = ((uint8_t)frame_data[mask_offset + 1]) << 0;
      header.masking_key[2] = ((uint8_t)frame_data[mask_offset + 2]) << 0;
      header.masking_key[3] = ((uint8_t)frame_data[mask_offset + 3]) << 0;
    } else {
      header.masking_key[0] = 0;
      header.masking_key[1] = 0;
      header.masking_key[2] = 0;
      header.masking_key[3] = 0;
    }

    if (frame_data.size() < header.header_size + header.N) {
      // We don't have enough data for the payload.
      break;
    }

    // We have enough data for the entire frame.
    ByteSpanConst message(frame_data.data() + header.header_size, header.N);
    if (header.mask) {
      // We need to store into a modifyable vector so that we can XOR the payload with the mask.
      static thread_local std::vector<std::uint8_t> message_buffer;
      message_buffer.clear();
      message_buffer.insert(message_buffer.end(), message.begin(), message.end());
      for (std::size_t i = 0; i < message.size(); i++) {
        message_buffer[i] ^= header.masking_key[i % 4];
      }
      message = message_buffer;
    }

    if (header.opcode == detail::WebsocketHeader::OpcodeType::TEXT_FRAME ||
        header.opcode == detail::WebsocketHeader::OpcodeType::BINARY_FRAME ||
        header.opcode == detail::WebsocketHeader::OpcodeType::CONTINUATION) {
      if (header.fin && pending_received_message.empty()) {
        // This is the complete message, pass it up immediately.
        if (!on_message(message)) {
          // This connection was closed during the handling of this message. Stop.
          return false;
        }
      } else {
        // Otherwise append to the pending received message (as a single message can come in
        // chunks).
        pending_received_message.insert(pending_received_message.end(), message.begin(),
                                        message.end());

        // And potentially send that up.
        if (header.fin) {
          if (!on_message(pending_received_message)) {
            // This connection was closed during the handling of this message. Stop.
            return false;
          }
          pending_received_message.clear();
        }
      }
    } else if (header.opcode == detail::WebsocketHeader::OpcodeType::PING) {
      static thread_local std::vector<std::uint8_t> pong_output;
      SerialiseFrame(detail::WebsocketHeader::PONG, message, pong_output);
      send_output(pong_output);
    } else if (header.opcode == detail::WebsocketHeader::OpcodeType::PONG) {
      // Do nothing.
    } else if (header.opcode == detail::WebsocketHeader::OpcodeType::CLOSE) {
      return false;
    } else {
      spdlog::debug("Receieved unexpected websocket frame type. Closing.");
      return false;
    }

    bytes_consumed += header.header_size + header.N;
  }

  // Remove the consumed data.
  pending_received_data.erase(pending_received_data.begin(),
                              pending_received_data.begin() + bytes_consumed);
  return true;
}

void WebsocketSerialisation::SerialiseFrame(int frame_type, ByteSpanConst message,
                                            std::vector<std::uint8_t>& output) {
  // Adapted from https://github.com/dhbaird/easywsclient/blob/master/easywsclient.cpp#L386.
  const std::uint8_t kMaskingKey[4] = {0x12, 0x34, 0x56, 0x78};

  detail::WebsocketHeader::OpcodeType message_type =
      static_cast<detail::WebsocketHeader::OpcodeType>(frame_type);
  output.clear();
  output.assign(2 + (message.size() >= 126 ? 2 : 0) + (message.size() >= 65536 ? 6 : 0) +
                    (detail::kUseMask ? 4 : 0),
                0);
  output[0] = 0x80 | message_type;
  if (message.size() < 126) {
    output[1] = (message.size() & 0xFF) | (detail::kUseMask ? 0x80 : 0);
    if (detail::kUseMask) {
      output[2] = kMaskingKey[0];
      output[3] = kMaskingKey[1];
      output[4] = kMaskingKey[2];
      output[5] = kMaskingKey[3];
    }
  } else if (message.size() < 65536) {
    output[1] = 126 | (detail::kUseMask ? 0x80 : 0);
    output[2] = (message.size() >> 8) & 0xff;
    output[3] = (message.size() >> 0) & 0xff;
    if (detail::kUseMask) {
      output[4] = kMaskingKey[0];
      output[5] = kMaskingKey[1];
      output[6] = kMaskingKey[2];
      output[7] = kMaskingKey[3];
    }
  } else {
    output[1] = 127 | (detail::kUseMask ? 0x80 : 0);
    output[2] = (message.size() >> 56) & 0xff;
    output[3] = (message.size() >> 48) & 0xff;
    output[4] = (message.size() >> 40) & 0xff;
    output[5] = (message.size() >> 32) & 0xff;
    output[6] = (message.size() >> 24) & 0xff;
    output[7] = (message.size() >> 16) & 0xff;
    output[8] = (message.size() >> 8) & 0xff;
    output[9] = (message.size() >> 0) & 0xff;
    if (detail::kUseMask) {
      output[10] = kMaskingKey[0];
      output[11] = kMaskingKey[1];
      output[12] = kMaskingKey[2];
      output[13] = kMaskingKey[3];
    }
  }

  // Then add the message payload.
  output.insert(output.end(), message.begin(), message.end());

  if (detail::kUseMask) {
    std::size_t message_offset = output.size() - message.size();
    for (std::size_t i = 0; i < message.size(); i++) {
      output[message_offset + i] ^= kMaskingKey[i % 4];
    }
  }
}

UnorderedMap<std::string, std::string>
WebsocketSerialisation::ParseReceivedHttpData(ByteSpanConst http_data) {
  std::uint64_t cursor = 0;
  auto get_next_line_checked = [&]() {
    std::uint64_t beginning_of_line = cursor;
    while (true) {
      if (cursor + 1 >= http_data.size()) {
        // We have reached the end without a new line, this fails the requirement of this method.
        RELEASE_ASSERT(false);
      }

      if (http_data[cursor] == '\r' && http_data[cursor + 1] == '\n') {
        // This is the line break.
        std::uint64_t end_of_line = cursor;
        cursor += 2;
        return std::string_view{reinterpret_cast<const char*>(&http_data[beginning_of_line]),
                                end_of_line - beginning_of_line};
      }

      cursor++;
    }
  };

  // Skip past the HTTP line.
  get_next_line_checked();

  // Then parse the headers until we get to an empty line, which must happen (as a requirement of
  // this method).
  UnorderedMap<std::string, std::string> headers;
  while (true) {
    std::string_view header_line = get_next_line_checked();
    if (header_line.size() == 0) {
      // We have reached the end.
      return headers;
    }

    auto split_index = header_line.find(": ");
    if (split_index == std::string::npos) {
      // This is an invalid header. Skip.
      continue;
    }

    // Pull out the key and value.
    std::string key{header_line.substr(0, split_index)};
    std::string value{header_line.substr(split_index + 2)};

    // Then convert the key to lower case.
    std::transform(key.begin(), key.end(), key.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    headers.emplace(key, value);
  }
}

bool WebsocketSerialisation::ServerHandshakeRespond(
    const UnorderedMap<std::string, std::string>& request_headers,
    FunctionView<void(ByteSpanConst)> send_output) {
  RELEASE_ASSERT(is_server);

  if (!request_headers.count("sec-websocket-key")) {
    // The client did not send us a valid websocket key. Respond and close the connection.
    static thread_local std::string message;
    message.clear();
    message += "HTTP/1.1 426 Upgrade Required\r\n";
    message += "Upgrade: websocket\r\n";
    message += "Connection: Upgrade\r\n";
    message += "\r\n";
    send_output(StringViewToByteSpan(message));
    return false;
  }

  // Pull out the websocket key.
  std::string websocket_key = std::string{request_headers.at("sec-websocket-key")};

  // Concatenate it with the websocket magic string.
  websocket_key += "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

  // Take the SHA1 hash.
  std::array<std::uint8_t, 20> hash = Sha1Hash(ByteSpanConst(
      reinterpret_cast<const std::uint8_t*>(websocket_key.data()), websocket_key.size()));

  // Convert that hash to base64.
  std::string base64_hash;
  EncodeBase64Data(hash, base64_hash);

  // Send the WebSocket handshake HTTP response.
  static thread_local std::string message;
  message.clear();
  message += "HTTP/1.1 101 Switching Protocols\r\n";
  message += "Upgrade: websocket\r\n";
  message += "Connection: Upgrade\r\n";
  message += "Sec-WebSocket-Accept: " + base64_hash + "\r\n";
  message += "\r\n";
  send_output(StringViewToByteSpan(message));

  send_has_finished_upgrade = true;
  // Send any data we had buffered until the handshake was complete.
  send_output(pending_sent_data_before_handshake);
  pending_sent_data_before_handshake.clear();
  pending_sent_data_before_handshake.shrink_to_fit();
  return true;
}

}  // namespace ws
}  // namespace somnia