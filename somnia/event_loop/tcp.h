#pragma once
#include "somnia/event_loop/event_loop.h"
#include "somnia/lib/common.h"
#include "timer.h"
#include <tlsuv/tls_engine.h>
#include <tlsuv/tlsuv.h>
#include <uv.h>
#include <string>

namespace somnia::event_loop {

#define LIB_UV_CHECKED(x)                                                 \
  {                                                                       \
    int _lib_uv_result = (x);                                             \
    if (_lib_uv_result < 0) {                                             \
      spdlog::error("libuv failed with {}", uv_strerror(_lib_uv_result)); \
      RELEASE_ASSERT(_lib_uv_result >= 0);                                \
    }                                                                     \
  }

struct NoConnectionData {};

enum class TcpConnectionStatus { CONNECTING, CONNECTED, DISCONNECTED };

struct InsecureLibUvWrapper {
  using SocketType = uv_tcp_t;
  static constexpr bool kRequiresHostnameConnect = false;

  static int Init(uv_loop_t* loop, SocketType* socket) {
    return uv_tcp_init(loop, socket);
  }

  static void SetNoDelay(SocketType* socket, int nodelay) {
    uv_tcp_nodelay(socket, nodelay);
  }

  static void SetKeepAlive(SocketType* socket, int enable, unsigned int delay) {
    uv_tcp_keepalive(socket, enable, delay);
  }

  static int GetSockName(const SocketType* socket, struct sockaddr* name, int* namelen) {
    return uv_tcp_getsockname(socket, name, namelen);
  }

  static int GetPeerName(const SocketType* socket, struct sockaddr* name, int* namelen) {
    return uv_tcp_getpeername(socket, name, namelen);
  }

  static std::size_t GetWriteQueueSize(const SocketType* socket) {
    return socket->write_queue_size;
  }

  static int Connect(uv_connect_t* req, SocketType* socket, const struct addrinfo* addr,
                     uv_connect_cb cb) {
    return uv_tcp_connect(req, socket, addr->ai_addr, cb);
  }

  static int Write(uv_write_t* req, SocketType* socket, uv_buf_t* buf, uv_write_cb cb) {
    return uv_write(req, reinterpret_cast<uv_stream_t*>(socket), buf, 1, cb);
  }

  static int ReadStart(SocketType* socket, uv_alloc_cb alloc_cb, uv_read_cb read_cb) {
    return uv_read_start(reinterpret_cast<uv_stream_t*>(socket), alloc_cb, read_cb);
  }

  static void Close(SocketType* socket, uv_close_cb close_cb) {
    uv_close(reinterpret_cast<uv_handle_t*>(socket), close_cb);
  }

  static void Free(SocketType* socket) {
    delete socket;
  }
};

// This struct manages destroying the default TLS context when the process exits.
struct DefaultTLSUVContext {
  DefaultTLSUVContext() {
    context = default_tls_context(nullptr, 0);
  }

  ~DefaultTLSUVContext() {
    context->free_ctx(context);
  }

  NON_COPYABLE_OR_MOVABLE(DefaultTLSUVContext);

  tls_context* GetContext() {
    return context;
  }

private:
  tls_context* context = nullptr;
};

inline static DefaultTLSUVContext kDefaultTLSUVContext;

struct SecureLibUvWrapper {
  using SocketType = tlsuv_stream_t;
  static constexpr bool kRequiresHostnameConnect = true;

  static int Init(uv_loop_t* loop, SocketType* socket) {
    return tlsuv_stream_init(loop, socket, kDefaultTLSUVContext.GetContext());
  }

  static void SetNoDelay(SocketType* socket, int nodelay) {
    tlsuv_stream_nodelay(socket, nodelay);
  }

  static void SetKeepAlive(SocketType* socket, int enable, unsigned int delay) {
    tlsuv_stream_keepalive(socket, enable, delay);
  }

  static int GetSockName(const SocketType* socket, struct sockaddr* name, int* namelen) {
    RELEASE_ASSERT(false);
    return -1;
  }

  static int GetPeerName(const SocketType* socket, struct sockaddr* name, int* namelen) {
    RELEASE_ASSERT(false);
    return -1;
  }

  static std::size_t GetWriteQueueSize(const SocketType* socket) {
    RELEASE_ASSERT(false);
    return 0;
  }

  static int Connect(uv_connect_t* req, SocketType* socket, const char* hostname, int port,
                     uv_connect_cb cb) {
    return tlsuv_stream_connect(req, socket, hostname, port, cb);
  }

  static int Write(uv_write_t* req, SocketType* socket, uv_buf_t* buf, uv_write_cb cb) {
    return tlsuv_stream_write(req, socket, buf, cb);
  }

  static int ReadStart(SocketType* socket, uv_alloc_cb alloc_cb, uv_read_cb read_cb) {
    return tlsuv_stream_read_start(socket, alloc_cb, read_cb);
  }

  static void Close(SocketType* socket, uv_close_cb close_cb) {
    tlsuv_stream_close(socket, close_cb);
  }

  static void Free(SocketType* socket) {
    tlsuv_stream_free(socket);
    delete socket;
  }
};

// This is a TcpSocket which runs on an EventLoop. You can connect to a TCP server by creating one
// of these, and then calling `Connect`.
//
// `ConnectionData` is a user-defined type which can be used to store data on the TcpSocket. This is
// so that you can store connection related data without looking up the socket in a map.
//
// This entire class is not thread safe, and should only be accessed from the same thread as the
// event loop.
template <typename ConnectionData = NoConnectionData, bool kUseSSL = false>
struct TcpSocket {
  using LibUvWrapper = std::conditional_t<kUseSSL, SecureLibUvWrapper, InsecureLibUvWrapper>;
  using LivUvSocket = typename LibUvWrapper::SocketType;

  struct Interface {
    virtual ~Interface() = default;

    // Called exactly once for all sockets which end being successfully connected. If the
    // application returns false, the connection will be rejected and `OnSocketClosed` will not be
    // called. Clients must always return true.
    virtual bool OnSocketConnected(TcpSocket& socket) = 0;
    // Called exactly once for all sockets which fail to connect.
    virtual void OnSocketFailedToConnect(TcpSocket& socket) = 0;
    // Called exactly once for any socket which had OnSocketConnected called and returned true.
    virtual void OnSocketClosed(TcpSocket& socket) = 0;
    // Called whenever data is received on a socket.
    virtual void OnSocketReceiveData(TcpSocket& socket, ByteSpanConst data) = 0;
  };

  // This is for the application to use.
  std::unique_ptr<ConnectionData> connection_data;

  TcpSocket(EventLoop& event_loop, Interface& interface)
  : event_loop{event_loop}, interface{interface} {
    // Create the socket.
    socket = std::make_unique<LivUvSocket>();
    LIB_UV_CHECKED(LibUvWrapper::Init(event_loop.GetLoop(), socket.get()));

    // And point it to this.
    socket->data = this;
  }

  ~TcpSocket() {
    Close();

    // Mark that this socket is destroyed to avoid firing callbacks on destroyed callbacks.
    *tcp_socket_is_alive = false;
  }

  NON_COPYABLE_OR_MOVABLE(TcpSocket);

  void EnableNoDelay() {
    LibUvWrapper::SetNoDelay(socket.get(), 1);
  }

  void EnableKeepAlive(RealClock::duration timeout) {
    LibUvWrapper::SetKeepAlive(socket.get(), 1,
                               std::chrono::duration_cast<std::chrono::seconds>(timeout).count());
  }

  std::string GetLocalAddress(bool include_port = true) const {
    if (!socket) {
      // The socket has been closed.
      return "closed";
    }

    // Get the local socket address.
    sockaddr_storage address_name;
    int address_name_length = sizeof(address_name);
    int result = LibUvWrapper::GetSockName(socket.get(), reinterpret_cast<sockaddr*>(&address_name),
                                           &address_name_length);
    if (result == UV_ENOTCONN) {
      // The socket is not connected.
      return "not_connected";
    }
    LIB_UV_CHECKED(result);
    return GetSocketAddressString(address_name, include_port);
  }

  std::string GetRemoteAddress(bool include_port = true) const {
    if (!socket) {
      // The socket has been closed.
      return "closed";
    }

    // Get the remote socket address.
    sockaddr_storage address_name;
    int address_name_length = sizeof(address_name);
    int result = LibUvWrapper::GetPeerName(socket.get(), reinterpret_cast<sockaddr*>(&address_name),
                                           &address_name_length);
    if (result == UV_ENOTCONN) {
      // The socket is not connected.
      return "not_connected";
    }
    LIB_UV_CHECKED(result);
    return GetSocketAddressString(address_name, include_port);
  }

  TcpConnectionStatus GetConnectionStatus() const {
    return connection_status;
  }

  std::uint64_t GetNumBytesInWriteQueue() const {
    return LibUvWrapper::GetWriteQueueSize(socket.get());
  }

  bool BindToSpecificLocalAddress(const std::string& local_address) {
    static_assert(!kUseSSL, "Unsupported for SSL sockets");

    sockaddr_in addr;
    uv_ip4_addr(local_address.c_str(), 0, &addr);

    uv_tcp_t* uv_socket = socket.get();
    int bind_error = uv_tcp_bind(uv_socket, (const struct sockaddr*)&addr, 0);
    if (bind_error < 0) {
      spdlog::warn("Failed to bind socket to {}: {}", local_address, uv_strerror(bind_error));
      return false;
    }
    return true;
  }

  void Connect(const std::string& hostname, std::uint16_t port) {
    RELEASE_ASSERT(connection_status == TcpConnectionStatus::CONNECTING);

    auto on_connect = [](uv_connect_t* request, int status) {
      // Pull out the socket handle from the request, this is guaranteed to still be alive.
      LivUvSocket* socket_handle = static_cast<LivUvSocket*>(request->data);

      // Free the request.
      delete request;

      // Try and get the socket from the socket handle.
      Optional<TcpSocket&> tcp_socket = GetTcpSocketFromHandle(socket_handle);
      if (!tcp_socket) {
        // This socket has been destroyed.
        return;
      }

      if (status != 0 && status != UV_ECANCELED) {
        // When the socket has been closed, this returns UV_ECANCELED.
        // For other errors, we should close the socket ourselves (and
        // the socket memory is still guaranteed to be alive).
        spdlog::warn("Error connecting TCP socket: {}. Closing socket.", uv_strerror(status));
        tcp_socket->Close();
      }

      if (status == 0) {
        // This connection was successful.
        tcp_socket->OnConnected();
      }
    };

    if constexpr (LibUvWrapper::kRequiresHostnameConnect) {
      // Heap allocate a request object.
      uv_connect_t* request = new uv_connect_t;

      // And point it to the libuv socket handle, which is guaranteed to stay alive past this
      // callback.
      request->data = socket.get();

      // Our libuv wrapper requires us to connect directly with the hostname.
      int connect_result =
          LibUvWrapper::Connect(request, socket.get(), hostname.c_str(), port, on_connect);

      if (connect_result < 0) {
        spdlog::warn("Failed to connect: {}", uv_err_name(connect_result));
      }
    } else {
      // Our libuv wrapper requires us to resolve the hostname ourselves.
      ResolveHostname(hostname, port, [this, hostname, on_connect](struct addrinfo* address) {
        if (address == nullptr) {
          spdlog::warn("Could not connect TCP socket to {} as resolving the hostname failed.",
                       hostname);
          return;
        }

        if (connection_status != TcpConnectionStatus::CONNECTING) {
          // We are no longer in the process of connecting.
          return;
        }

        // Heap allocate a request object.
        uv_connect_t* request = new uv_connect_t;

        // And point it to the libuv socket handle, which is guaranteed to stay alive past this
        // callback.
        request->data = socket.get();

        int connect_result = LibUvWrapper::Connect(request, socket.get(), address, on_connect);
        if (connect_result < 0) {
          spdlog::warn("Failed to connect: {}", uv_err_name(connect_result));
        }
      });
    }
  }

  void Write(std::vector<std::uint8_t> data) {
    if (data.empty()) {
      // Nothing to write.
      return;
    }

    // We can only write data when we are connected.
    RELEASE_ASSERT(connection_status == TcpConnectionStatus::CONNECTED);

    // Allocate a new write request.
    WriteRequest* write_request = AllocateWriteRequest();
    write_request->request.data = write_request;
    write_request->socket_handle = socket.get();
    // And move ownership of the data.
    write_request->data = std::move(data);

    // And initialise the buffer.
    write_request->buffer = uv_buf_init(reinterpret_cast<char*>(write_request->data->data()),
                                        write_request->data->size());

    // And send off the request.
    int write_result = LibUvWrapper::Write(
        (uv_write_t*)&write_request->request, socket.get(), &write_request->buffer,
        [](uv_write_t* request, int status) {
          WriteRequest& write_request = *static_cast<WriteRequest*>(request->data);

          // Try and get the socket from the socket handle.
          Optional<TcpSocket&> tcp_socket = GetTcpSocketFromHandle(write_request.socket_handle);
          if (!tcp_socket) {
            // This socket has been destroyed. Delete the write request object without returning it
            // to the allocation pool (which has been destroyed).
            delete &write_request;
            return;
          }

          if (status != 0 && status != UV_ECANCELED) {
            // When the socket has been closed, this returns UV_ECANCELED.
            // For other errors, we should close the socket ourselves (and
            // the socket memory is still guaranteed to be alive).
            spdlog::warn("Error writing on TCP socket. Closing socket.");
            tcp_socket->Close();

            // And directly destroy the write request, because we may have destroyed the TcpSocket
            // object during the socket close.
            delete &write_request;
            return;
          }

          // Free the write request.
          tcp_socket->FreeWriteRequest(&write_request);
        });
    if (write_result < 0) {
      spdlog::info("Failed to write: {}", uv_strerror(write_result));

      // Free the write request.
      FreeWriteRequest(write_request);
      return;
    }
  }

  void Close() {
    if (connection_status == TcpConnectionStatus::DISCONNECTED) {
      // We have already closed this socket.
      return;
    }

    // Close the socket.
    RELEASE_ASSERT(socket);
    connection_status = TcpConnectionStatus::DISCONNECTED;

    // Clear the user data on the socket object, so the other callbacks know the socket has been
    // closed. uv_close will always be the last callback fired on this socket, so the `socket`
    // object will outlive all other callbacks. This is checked in GetTcpSocketFromHandle.
    socket->data = nullptr;

    // Release the socket struct and then asynchronously close it.
    LibUvWrapper::Close(socket.release(), [](uv_handle_t* handle) {
      // And destroy the socket handle.
      LivUvSocket* socket = (LivUvSocket*)handle;
      LibUvWrapper::Free(socket);
    });

    if (has_sent_open_notification) {
      // Fire the on closed callback.
      interface.OnSocketClosed(*this);
    } else {
      // We never connected the socket. Fire the connection failed callback.
      interface.OnSocketFailedToConnect(*this);
    }
  }

private:
  template <typename I>
  friend struct TcpServer;

  struct WriteRequest {
    Optional<std::vector<std::uint8_t>> data;
    uv_write_t request;
    uv_buf_t buffer;
    // We keep a pointer to the libuv socket handle, as this is guaranteed to outlive any write
    // callback. `TcpSocket` is stored in the user data of this socket handle.
    LivUvSocket* socket_handle;
  };

  EventLoop& event_loop;
  Interface& interface;
  std::unique_ptr<LivUvSocket> socket;
  bool has_sent_open_notification = false;
  std::vector<std::unique_ptr<WriteRequest>> allocated_write_requests;
  TcpConnectionStatus connection_status = TcpConnectionStatus::CONNECTING;
  // This is used to track if this object is alive in callbacks which are not ordered w.r.t. Close
  // (hostname resolution).
  std::shared_ptr<bool> tcp_socket_is_alive = std::make_shared<bool>(true);

  static Optional<TcpSocket&> GetTcpSocketFromHandle(LivUvSocket* handle) {
    if (handle->data == nullptr) {
      // `Close` clears the user data on the socket handle to signal that the socket has been
      // destroyed.
      return std::nullopt;
    } else {
      // Otherwise we store the `TcpSocket` pointer on the handle user data.
      return *static_cast<TcpSocket*>(handle->data);
    }
  }

  void OnConnected() {
    connection_status = TcpConnectionStatus::CONNECTED;
    RELEASE_ASSERT(!has_sent_open_notification);
    bool accept_connection = interface.OnSocketConnected(*this);
    if (accept_connection) {
      // The connection has been accepted. Mark that we have successfully sent the open notification
      // (so that the close notification is called).
      has_sent_open_notification = true;
    } else {
      // The connection has been rejected. Close the socket.
      Close();
      return;
    }

    // Start reading data.
    LibUvWrapper::ReadStart(
        socket.get(),
        [](uv_handle_t* handle, size_t suggested_size, uv_buf_t* buf) {
          // This is the callback to allocate a buffer for reading.
          buf->base = (char*)malloc(suggested_size);
          buf->len = suggested_size;
        },
        [](uv_stream_t* handle, ssize_t bytes_read, const uv_buf_t* buf) {
          // Get the socket handle, which points to our TcpSocket.
          LivUvSocket* socket_handle = reinterpret_cast<LivUvSocket*>(handle);

          // Try and get the TcpSocket object.
          Optional<TcpSocket&> tcp_socket = GetTcpSocketFromHandle(socket_handle);
          if (!tcp_socket) {
            // The TcpSocket has been closed. Free the buffer and drop the read.
            free(buf->base);
            return;
          }

          if (bytes_read < 0) {
            if (bytes_read == UV_EOF) {
              // The other side has closed the connection. Close it our side gracefully.
              tcp_socket->Close();
            } else {
              spdlog::warn("Error reading from TcpSocket: {}. Closing", uv_err_name(bytes_read));
              tcp_socket->Close();
            }
          } else {
            // Pass the received data to the interface.
            DEBUG_ASSERT(tcp_socket->has_sent_open_notification);
            tcp_socket->interface.OnSocketReceiveData(
                *tcp_socket,
                ByteSpanConst(reinterpret_cast<const std::uint8_t*>(buf->base), bytes_read));
          }

          // And then free the buffer.
          free(buf->base);
        });
  }

  WriteRequest* AllocateWriteRequest() {
    if (allocated_write_requests.size() > 0) {
      // Use one of our pre-allocated write requests, releasing ownership.
      WriteRequest* write_request = allocated_write_requests.back().release();
      allocated_write_requests.pop_back();
      return write_request;
    } else {
      // Allocate a new one.
      return new WriteRequest;
    }
  }

  void FreeWriteRequest(WriteRequest* write_request) {
    // Always free the buffer that the write request points to.
    write_request->data.reset();

    // And then potentially keep the write request allocation.
    static constexpr std::size_t kMaxNumAllocatedWriteRequests = 1024;
    if (allocated_write_requests.size() >= kMaxNumAllocatedWriteRequests) {
      // We have too many allocated write requests, just free it.
      delete write_request;
    } else {
      // Take ownership of the write request in our allocated buffer.
      allocated_write_requests.emplace_back(std::unique_ptr<WriteRequest>(write_request));
    }
  }

  void ResolveHostname(const std::string& hostname, std::uint16_t port,
                       std::function<void(struct addrinfo* addrinfo)> callback) {
    struct Request {
      uv_getaddrinfo_t request;
      std::function<void(struct addrinfo* addrinfo)> callback;
    };

    // Heap allocate a request.
    Request* request = new Request;
    request->request.data = request;
    request->callback = [is_alive = tcp_socket_is_alive, callback](struct addrinfo* addrinfo) {
      if (!*is_alive) {
        // This socket has been destroyed. Don't fire the callback.
        return;
      }

      callback(addrinfo);
    };

    // Build the resolve parameters.
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = PF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    auto on_resolved = [](uv_getaddrinfo_t* req, int status, struct addrinfo* result) {
      Request& request = *static_cast<Request*>(req->data);
      if (status < 0) {
        spdlog::info("Failed to resolve hostname: {}", uv_strerror(status));
        request.callback(nullptr);
      } else {
        request.callback(result);
        uv_freeaddrinfo(result);
      }

      // And delete the request.
      delete &request;
    };

    std::string port_string = std::to_string(port);
    int resolve_result = uv_getaddrinfo(event_loop.GetLoop(), &request->request, on_resolved,
                                        hostname.c_str(), port_string.c_str(), &hints);
    if (resolve_result < 0) {
      spdlog::info("Failed to resolve hostname: {}", uv_strerror(resolve_result));
      // Fire the response callback.
      request->callback(nullptr);
      // Free the request.
      delete request;
    }
  }

  static std::string GetSocketAddressString(const sockaddr_storage& address_name,
                                            bool include_port = true) {
    // Get the IP string from the sockaddr.
    char ip_string[300];
    int result = uv_ip_name(reinterpret_cast<const sockaddr*>(&address_name), ip_string, 300);
    LIB_UV_CHECKED(result);

    // Get the port from the sockaddr.
    int port = 0;
    if (address_name.ss_family == AF_INET) {
      const struct sockaddr_in* addr_i4 = (const struct sockaddr_in*)&address_name;
      port = addr_i4->sin_port;
    } else if (address_name.ss_family == AF_INET6) {
      const struct sockaddr_in6* addr_i6 = (const struct sockaddr_in6*)&address_name;
      port = addr_i6->sin6_port;
    }

    if (include_port) {
      return std::string(ip_string) + ":" + std::to_string(port);
    }
    return std::string(ip_string);
  }
};

// This is wrapper around TcpSocket which will:
// * Buffer up all writes until the socket is connected.
// * Retry the connection with an exponential backoff if the connection fails.
template <typename ConnectionData = NoConnectionData, bool kUseSSL = false>
struct TcpClient : public TcpSocket<ConnectionData, kUseSSL>::Interface {
  struct Interface {
    // Called exactly once if the client successully connected.
    virtual void OnClientConnected(TcpClient& client) {}
    // Called exactly once when the client is disconnected, if OnClientConnected called.
    virtual void OnClientClosed(TcpClient& client) {}
    // Called whenever data is received on the client.
    virtual void OnClientReceiveData(TcpClient& client, ByteSpanConst data) {}
  };

  using Socket = TcpSocket<ConnectionData, kUseSSL>;

  TcpClient(EventLoop& event_loop, Interface& interface, const std::string& hostname,
            std::uint16_t port, const Optional<std::string>& local_address = std::nullopt)
  : event_loop{event_loop}, interface{interface}, hostname{hostname}, port{port} {
    // Create the first socket.
    socket = std::make_unique<Socket>(event_loop, *this);

    if (local_address) {
      if constexpr (kUseSSL) {
        // Unsupported for SSL sockets.
        RELEASE_ASSERT(false);
      } else {
        bool success = socket->BindToSpecificLocalAddress(*local_address);
        if (!success) {
          spdlog::warn("Failed to connect TCP socket as couldn't bind to local address");
          return;
        }
      }
    }

    // And connect it.
    socket->Connect(hostname, port);
  }

  ~TcpClient() {
    Close();
  }

  NON_COPYABLE_OR_MOVABLE(TcpClient);

  TcpConnectionStatus GetConnectionStatus() const {
    return connection_status;
  }

  void Write(std::vector<std::uint8_t> data) {
    if (connection_status == TcpConnectionStatus::CONNECTED) {
      // We are connected. Write the data.
      socket->Write(std::move(data));
    } else if (connection_status == TcpConnectionStatus::CONNECTING) {
      // We are still waiting to connect. Add the data to our pending data.
      pending_written_data.insert(pending_written_data.end(), data.begin(), data.end());
    } else {
      // We are disconnected. Drop the message.
    }
  }

  void Close() {
    // Close the socket.
    socket->Close();

    // Destroy the socket.
    socket.reset();

    // And update the connection status.
    connection_status = TcpConnectionStatus::DISCONNECTED;
  }

private:
  EventLoop& event_loop;
  Interface& interface;
  std::string hostname;
  std::uint16_t port;
  TcpConnectionStatus connection_status = TcpConnectionStatus::CONNECTING;
  std::unique_ptr<Socket> socket;
  std::vector<std::uint8_t> pending_written_data;
  MonotonicClock::duration next_connection_timeout = std::chrono::seconds(1);
  std::unique_ptr<Timer> reconnection_timer;

  virtual bool OnSocketConnected(Socket&) override {
    spdlog::debug("TCP client connected to {}:{}", hostname, port);

    // Our socket connected. We will now no longer reconnect.
    RELEASE_ASSERT(connection_status == TcpConnectionStatus::CONNECTING);
    connection_status = TcpConnectionStatus::CONNECTED;

    // Flush the pending written data.
    socket->Write(std::move(pending_written_data));

    // And notify the interface.
    interface.OnClientConnected(*this);
    return true;
  }

  virtual void OnSocketFailedToConnect(Socket&) override {
    RELEASE_ASSERT(connection_status == TcpConnectionStatus::CONNECTING);
    RELEASE_ASSERT(socket->GetConnectionStatus() == TcpConnectionStatus::DISCONNECTED);

    spdlog::info("TCP client {} failed to connect to {}:{}. Reconnecting in {} milliseconds.",
                 (void*)this, hostname, port, DurationToUnixMillis(next_connection_timeout));

    // Our socket failed to connect. Retry connecting with an exponential backoff.
    if (!reconnection_timer) {
      reconnection_timer = std::make_unique<Timer>(event_loop, [this] {
        // Reconnect the socket.
        socket.reset();
        socket = std::make_unique<Socket>(event_loop, *this);
        socket->Connect(hostname, port);
      });
    }
    reconnection_timer->Start(next_connection_timeout, std::nullopt);

    next_connection_timeout *= 2;
    next_connection_timeout =
        std::min<MonotonicClock::duration>(next_connection_timeout, std::chrono::seconds(30));
  }

  virtual void OnSocketClosed(Socket& socket) override {
    spdlog::debug("TCP client disconnected from {}:{}", hostname, port);

    // Our socket which was connected closed. We are now disconnected and will never reconnect.
    connection_status = TcpConnectionStatus::DISCONNECTED;

    // Notify the interface.
    interface.OnClientClosed(*this);
  }

  virtual void OnSocketReceiveData(Socket&, ByteSpanConst data) override {
    // Notify the interface.
    interface.OnClientReceiveData(*this, data);
  }
};

template <typename ConnectionData = NoConnectionData>
using SSLTcpClient = TcpClient<ConnectionData, true>;

// This is a TcpServer, which can be bound to an address, and then create a
// `TcpSocket<ConnectionData` for each connection request. This class owns the memory of each socket
// which it creates.
template <typename ConnectionData>
struct TcpServer : public TcpSocket<ConnectionData>::Interface {
  TcpServer(EventLoop& event_loop, typename TcpSocket<ConnectionData>::Interface& socket_interface)
  : event_loop{event_loop}, socket_interface{socket_interface} {
    // Create the socket.
    LIB_UV_CHECKED(uv_tcp_init(event_loop.GetLoop(), server.get()));

    // And point it to this.
    server->data = this;
  }

  ~TcpServer() {
    // When we destroy one of our owned sockets, it will call OnSocketClosed, which will then
    // remove it from the owned map. If we left the owned sockets in that map, it will attempt to
    // call the destructor again.
    //
    // We avoid this case by moving all owned sockets out of that map, and then destroying
    // them independently.
    auto all_owned_sockets = std::move(client_sockets);
    client_sockets.clear();

    // And close the server.
    Close();
  }

  NON_COPYABLE_OR_MOVABLE(TcpServer);

  NO_DISCARD bool StartServer(const std::string& listen_hostname, std::uint16_t bind_port) {
    // Resolve the listen hostname or IP.
    struct addrinfo hints, *result;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    std::string port_string = std::to_string(bind_port);
    int status = getaddrinfo(listen_hostname == "0.0.0.0" ? NULL : listen_hostname.c_str(),
                             port_string.c_str(), &hints, &result);
    if (status != 0) {
      spdlog::error("Failed to resolve listen hostname {}: {}", listen_hostname,
                    gai_strerror(status));
      return false;
    }
    struct sockaddr_in* ip_address = reinterpret_cast<struct sockaddr_in*>(result->ai_addr);

    // Bind the socket.
    int bind_error = uv_tcp_bind(server.get(), (const struct sockaddr*)ip_address, 0);
    freeaddrinfo(result);
    if (bind_error < 0) {
      spdlog::error("Failed to bind server socket: {}:{}", listen_hostname, bind_port);
      return false;
    }

    // Listen on the server socket.
    int listen_error = uv_listen(
        (uv_stream_t*)server.get(), kMaxPendingConnections,
        [](uv_stream_t* server_stream, int status) {
          TcpServer& server = *static_cast<TcpServer*>(server_stream->data);
          // This is called for new client connections.
          if (status < 0) {
            spdlog::warn("Error receiving new connection: {}", status);
            return;
          }

          // Create a new Socket for this connection.
          std::unique_ptr<Socket> created_client_socket =
              std::unique_ptr<Socket>(new Socket(server.event_loop, server));
          Socket& client_socket = *created_client_socket;
          server.client_sockets.emplace(&client_socket, std::move(created_client_socket));

          // Accept this client socket.
          int accept_result = uv_accept(server_stream, (uv_stream_t*)client_socket.socket.get());
          if (accept_result != 0) {
            spdlog::warn("Error accepting new connection: {}", accept_result);

            // Close the client socket.
            client_socket.Close();
          }

          // Start the socket.
          client_socket.OnConnected();
        });
    if (listen_error < 0) {
      spdlog::error("Failed to listen on server socket {}:{}: {}", listen_hostname, bind_port,
                    uv_strerror(listen_error));
      return false;
    }

    return true;
  }

  void Close() {
    if (!server) {
      // The server has already been closed.
      return;
    }

    // Destroy all client sockets.
    client_sockets.clear();

    // Release the server struct and then asynchronously close it.
    RELEASE_ASSERT(server);
    uv_close((uv_handle_t*)server.release(), [](uv_handle_t* handle) {
      // And destroy the server.
      uv_tcp_t* socket = (uv_tcp_t*)handle;
      delete socket;
    });
  }

private:
  using Socket = TcpSocket<ConnectionData>;

  static constexpr std::size_t kMaxPendingConnections = 1024;
  EventLoop& event_loop;
  typename TcpSocket<ConnectionData>::Interface& socket_interface;
  std::unique_ptr<uv_tcp_t> server = std::make_unique<uv_tcp_t>();
  UnorderedMap<Socket*, std::unique_ptr<Socket>> client_sockets;

  virtual bool OnSocketConnected(TcpSocket<ConnectionData>& socket) override {
    // Notify the socket interface that this socket has been connected.
    return socket_interface.OnSocketConnected(socket);
  }

  virtual void OnSocketFailedToConnect(TcpSocket<ConnectionData>& socket) override {
    // Notify the socket interface that this socket failed to connect.
    socket_interface.OnSocketFailedToConnect(socket);
  }

  virtual void OnSocketClosed(TcpSocket<ConnectionData>& socket) override {
    // Notify the socket interface that this socket has been closed.
    socket_interface.OnSocketClosed(socket);

    // And remove from our map, freeing the memory.
    client_sockets.erase(&socket);
  }

  virtual void OnSocketReceiveData(TcpSocket<ConnectionData>& socket, ByteSpanConst data) override {
    // Notify the socket interface that this socket is receiving data.
    socket_interface.OnSocketReceiveData(socket, data);
  }
};

}  // namespace somnia::event_loop