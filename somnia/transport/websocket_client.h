#pragma once

#include "somnia/event_loop/tcp.h"
#include "somnia/lib/common.h"
#include "somnia/lib/function_view.h"
#include "somnia/smash/smash.h"
#include "somnia/transport/websocket_serialisation.h"

namespace somnia {
namespace ws {

struct Client : event_loop::TcpClient<>::Interface {
  using MessageHandler = std::function<void(ByteSpanConst)>;

  Client(event_loop::EventLoop& event_loop, const std::string& url,
         Optional<MonotonicClock::duration> write_flush_interval = std::chrono::milliseconds(5),
         const Optional<std::string>& local_address = std::nullopt);
  virtual ~Client();

  NON_COPYABLE_OR_MOVABLE(Client);

  // While this client's API is to send and receive byte string messages, this flag controls if we
  // send messages using TEXT or BINARY websocket frames, which can have an impact on some clients.
  // The default is BINARY frames, and this client will still accept either TEXT or BINARY frames
  // regardless of this flag.
  void EnableTextFrames(bool text_frames);
  event_loop::TcpConnectionStatus GetConnectionStatus() const;
  void SetMessageHandler(MessageHandler message_handler);
  void SendMessage(ByteSpanConst message);
  void Close();

private:
  using TcpClient = event_loop::TcpClient<>;

  std::unique_ptr<TcpClient> tcp_client;
  WebsocketSerialisation websocket_serialisation{false};
  bool use_text_frames = false;
  MessageHandler on_message;
  Optional<MonotonicClock::duration> write_flush_interval;
  std::vector<std::uint8_t> write_buffer;
  std::unique_ptr<event_loop::Timer> flush_timer;

  void WriteDataToSocket(ByteSpanConst data);
  void FlushBufferedWrites();
  virtual void OnClientConnected(TcpClient& client) override;
  virtual void OnClientClosed(TcpClient& client) override;
  virtual void OnClientReceiveData(TcpClient& client, ByteSpanConst data) override;
};

}  // namespace ws
}  // namespace somnia