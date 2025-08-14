#pragma once

#include "somnia/event_loop/tcp.h"
#include "somnia/lib/common.h"
#include "somnia/lib/function_view.h"
#include "somnia/transport/websocket_serialisation.h"

namespace somnia {
namespace http {

enum class HTTPVerb { GET, POST, HEAD, PUT, OPTIONS, UNKNOWN };

using HTTPStatus = std::int64_t;

const std::string& VerbToString(HTTPVerb verb);
const char* StatusCodeToString(HTTPStatus status_code);

struct HTTPRequest {
  HTTPVerb verb = HTTPVerb::GET;
  std::string path;
  UnorderedMap<std::string, std::string> headers;
  ByteSpanConst body;

  std::vector<std::uint8_t> Serialise(const std::string& hostname, std::uint16_t port) const;
};

template <typename Out>
Out& operator<<(Out& out, const HTTPRequest& o) {
  out << "Verb=" << VerbToString(o.verb) << " Path=" << o.path << " Headers=[";
  bool first = true;
  for (const auto& [name, value] : o.headers) {
    if (!first) {
      out << ", ";
    }
    out << name << "=" << value;
    first = false;
  }
  out << "]"
      << " Body=" << ByteSpanToStringView(o.body);
  return out;
}

struct HTTPResponse {
  HTTPStatus status_code;
  UnorderedMap<std::string, std::string> headers;
  ByteSpanConst body;

  std::vector<std::uint8_t> Serialise() const;
};

template <typename Out>
Out& operator<<(Out& out, const HTTPResponse& o) {
  out << "Status=" << StatusCodeToString(o.status_code) << " Headers=[";
  bool first = true;
  for (const auto& [name, value] : o.headers) {
    if (!first) {
      out << ", ";
    }
    out << name << "=" << value;
    first = false;
  }
  out << "]"
      << " Body=" << ByteSpanToStringView(o.body);
  return out;
}

struct HTTPRequestParser {
  HTTPRequestParser(std::function<void(const HTTPRequest&)> on_request);
  ~HTTPRequestParser();

  NON_COPYABLE_OR_MOVABLE(HTTPRequestParser);

  void Reset();
  bool FeedData(ByteSpanConst data);
  std::size_t NumPendingBytes() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
  std::function<void(const HTTPRequest&)> on_request;
  std::string current_url;
  std::string current_header_name;
  std::string current_header_value;
  UnorderedMap<std::string, std::string> current_headers;
  std::vector<std::uint8_t> current_body;
  std::size_t num_received_bytes_in_current_request = 0;

  static HTTPVerb MethodToVerb(std::uint8_t method);
};

struct HTTPResponseParser {
  HTTPResponseParser(std::function<void(const HTTPResponse&)> on_response);
  ~HTTPResponseParser();

  NON_COPYABLE_OR_MOVABLE(HTTPResponseParser);

  // This should be called whenever we should expect a response. The verb for the request must be
  // given.
  void ExpectResponseForRequest(HTTPVerb verb);
  void Reset();
  // If this returns false the connection should be closed.
  bool FeedData(ByteSpanConst data);
  void EnableProgressLogging(const std::string& response_name);
  // It is undefined to call this midway through a response being parsed.
  void DownloadNextResponseToFile(const std::string& file_name);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
  std::function<void(const HTTPResponse&)> on_response;
  std::string current_header_name;
  std::string current_header_value;
  UnorderedMap<std::string, std::string> current_headers;
  std::vector<std::uint8_t> current_body;
  std::deque<HTTPVerb> expected_request_queue;
  Optional<FileWriter> next_body_file_writer;
  Optional<std::string> progress_logging_name;
  MonotonicClock::time_point next_log_time{};
};

}  // namespace http
}  // namespace somnia
