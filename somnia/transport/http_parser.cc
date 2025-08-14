#include "somnia/transport/http_parser.h"
#include <llhttp.h>

namespace somnia {
namespace http {

const std::string& VerbToString(HTTPVerb verb) {
  switch (verb) {
  case HTTPVerb::GET: {
    static std::string string = "GET";
    return string;
  }
  case HTTPVerb::POST: {
    static std::string string = "POST";
    return string;
  }
  case HTTPVerb::HEAD: {
    static std::string string = "HEAD";
    return string;
  }
  case HTTPVerb::PUT: {
    static std::string string = "PUT";
    return string;
  }
  case HTTPVerb::OPTIONS: {
    static std::string string = "OPTIONS";
    return string;
  }
  default: {
    static std::string string = "UNKNOWN";
    return string;
  }
  }
}

const char* StatusCodeToString(HTTPStatus status_code) {
  switch (status_code) {
  // ####### 1xx - Informational #######
  case 100:
    return "Continue";
  case 101:
    return "Switching Protocols";
  case 102:
    return "Processing";
  case 103:
    return "Early Hints";

  // ####### 2xx - Successful #######
  case 200:
    return "OK";
  case 201:
    return "Created";
  case 202:
    return "Accepted";
  case 203:
    return "Non-Authoritative Information";
  case 204:
    return "No Content";
  case 205:
    return "Reset Content";
  case 206:
    return "Partial Content";
  case 207:
    return "Multi-Status";
  case 208:
    return "Already Reported";
  case 226:
    return "IM Used";

  // ####### 3xx - Redirection #######
  case 300:
    return "Multiple Choices";
  case 301:
    return "Moved Permanently";
  case 302:
    return "Found";
  case 303:
    return "See Other";
  case 304:
    return "Not Modified";
  case 305:
    return "Use Proxy";
  case 307:
    return "Temporary Redirect";
  case 308:
    return "Permanent Redirect";

  // ####### 4xx - Client Error #######
  case 400:
    return "Bad Request";
  case 401:
    return "Unauthorized";
  case 402:
    return "Payment Required";
  case 403:
    return "Forbidden";
  case 404:
    return "Not Found";
  case 405:
    return "Method Not Allowed";
  case 406:
    return "Not Acceptable";
  case 407:
    return "Proxy Authentication Required";
  case 408:
    return "Request Timeout";
  case 409:
    return "Conflict";
  case 410:
    return "Gone";
  case 411:
    return "Length Required";
  case 412:
    return "Precondition Failed";
  case 413:
    return "Content Too Large";
  case 414:
    return "URI Too Long";
  case 415:
    return "Unsupported Media Type";
  case 416:
    return "Range Not Satisfiable";
  case 417:
    return "Expectation Failed";
  case 418:
    return "I'm a teapot";
  case 421:
    return "Misdirected Request";
  case 422:
    return "Unprocessable Content";
  case 423:
    return "Locked";
  case 424:
    return "Failed Dependency";
  case 425:
    return "Too Early";
  case 426:
    return "Upgrade Required";
  case 428:
    return "Precondition Required";
  case 429:
    return "Too Many Requests";
  case 431:
    return "Request Header Fields Too Large";
  case 451:
    return "Unavailable For Legal Reasons";

  // ####### 5xx - Server Error #######
  case 500:
    return "Internal Server Error";
  case 501:
    return "Not Implemented";
  case 502:
    return "Bad Gateway";
  case 503:
    return "Service Unavailable";
  case 504:
    return "Gateway Timeout";
  case 505:
    return "HTTP Version Not Supported";
  case 506:
    return "Variant Also Negotiates";
  case 507:
    return "Insufficient Storage";
  case 508:
    return "Loop Detected";
  case 510:
    return "Not Extended";
  case 511:
    return "Network Authentication Required";

  default:
    spdlog::error("Unsupported status code {}", status_code);
    RELEASE_ASSERT(false);
    return "Unknown";
  }
}

std::vector<std::uint8_t> HTTPRequest::Serialise(const std::string& hostname,
                                                 std::uint16_t port) const {
  std::vector<std::uint8_t> serialised_request;
  auto write_string = [&](const std::string_view& string) {
    serialised_request.insert(serialised_request.end(),
                              reinterpret_cast<const std::uint8_t*>(string.data()),
                              reinterpret_cast<const std::uint8_t*>(string.data()) + string.size());
  };

  write_string(VerbToString(verb));
  write_string(" ");
  write_string(path);
  write_string(" HTTP/1.1\r\n");
  write_string("Host: ");
  write_string(hostname);
  write_string(":");
  write_string(std::to_string(port));
  write_string("\r\n");
  write_string("User-Agent: Somnia\r\n");
  write_string("Connection: keep-alive\r\n");
  write_string("Content-Length: ");
  write_string(std::to_string(body.size()));
  write_string("\r\n");
  for (const auto& [key, value] : headers) {
    write_string(key);
    write_string(": ");
    write_string(value);
    write_string("\r\n");
  }
  write_string("\r\n");
  serialised_request.insert(serialised_request.end(), body.begin(), body.end());
  return serialised_request;
}

std::vector<std::uint8_t> HTTPResponse::Serialise() const {
  std::vector<std::uint8_t> serialised_response;
  auto write_string = [&](const std::string& string) {
    serialised_response.insert(
        serialised_response.end(), reinterpret_cast<const std::uint8_t*>(string.data()),
        reinterpret_cast<const std::uint8_t*>(string.data()) + string.size());
  };

  write_string("HTTP/1.1 ");
  write_string(std::to_string(status_code));
  write_string(" ");
  write_string(StatusCodeToString(status_code));
  write_string("\r\n");
  write_string("Content-Length: ");
  write_string(std::to_string(body.size()));
  write_string("\r\n");
  for (const auto& [key, value] : headers) {
    write_string(key);
    write_string(": ");
    write_string(value);
    write_string("\r\n");
  }
  write_string("\r\n");
  serialised_response.insert(serialised_response.end(), body.begin(), body.end());

  return serialised_response;
}

struct HTTPRequestParser::Impl {
  llhttp_t http_parser;
  llhttp_settings_t http_settings;
};

HTTPRequestParser::HTTPRequestParser(std::function<void(const HTTPRequest&)> on_request)
: on_request(std::move(on_request)) {
  // Create the impl.
  impl = std::make_unique<Impl>();

  // Reset the parser.
  Reset();
}

HTTPRequestParser::~HTTPRequestParser() = default;

void HTTPRequestParser::Reset() {
  // Initialise the settings.
  llhttp_settings_init(&impl->http_settings);

  // Set the callbacks.
  impl->http_settings.on_url = [](llhttp_t* parser, const char* data, size_t length) -> int {
    HTTPRequestParser& http_parser = *static_cast<HTTPRequestParser*>(parser->data);
    http_parser.current_url.insert(http_parser.current_url.end(), data, data + length);
    return 0;
  };
  impl->http_settings.on_header_field = [](llhttp_t* parser, const char* data,
                                           size_t length) -> int {
    HTTPRequestParser& http_parser = *static_cast<HTTPRequestParser*>(parser->data);
    std::string lowercase_data = ToLowerCase(std::string{data, length});
    http_parser.current_header_name.insert(http_parser.current_header_name.end(),
                                           lowercase_data.begin(), lowercase_data.end());
    return 0;
  };
  impl->http_settings.on_header_value = [](llhttp_t* parser, const char* data,
                                           size_t length) -> int {
    HTTPRequestParser& http_parser = *static_cast<HTTPRequestParser*>(parser->data);
    http_parser.current_header_value.insert(http_parser.current_header_value.end(), data,
                                            data + length);
    return 0;
  };
  impl->http_settings.on_header_value_complete = [](llhttp_t* parser) -> int {
    HTTPRequestParser& http_parser = *static_cast<HTTPRequestParser*>(parser->data);
    http_parser.current_headers.emplace(std::move(http_parser.current_header_name),
                                        std::move(http_parser.current_header_value));
    http_parser.current_header_name.clear();
    http_parser.current_header_value.clear();
    return 0;
  };
  impl->http_settings.on_body = [](llhttp_t* parser, const char* data, size_t length) -> int {
    HTTPRequestParser& http_parser = *static_cast<HTTPRequestParser*>(parser->data);
    http_parser.current_body.insert(http_parser.current_body.end(), data, data + length);
    return 0;
  };
  impl->http_settings.on_message_complete = [](llhttp_t* parser) -> int {
    HTTPRequestParser& http_parser = *static_cast<HTTPRequestParser*>(parser->data);

    // Build the request.
    HTTPRequest request;
    request.verb = MethodToVerb(llhttp_get_method(parser));
    request.path = std::move(http_parser.current_url);
    request.headers = std::move(http_parser.current_headers);
    request.body = http_parser.current_body;

    // Fire the callback.
    http_parser.on_request(request);

    // And reset the data.
    http_parser.current_url.clear();
    DEBUG_ASSERT(http_parser.current_header_name.size() == 0);
    DEBUG_ASSERT(http_parser.current_header_value.size() == 0);
    http_parser.current_headers.clear();
    http_parser.current_body.clear();
    http_parser.num_received_bytes_in_current_request = 0;
    return 0;
  };

  // Initialise the parser.
  llhttp_init(&impl->http_parser, HTTP_BOTH, &impl->http_settings);

  // Set the user data to point to this parser object.
  impl->http_parser.data = this;
}

bool HTTPRequestParser::FeedData(ByteSpanConst data) {
  if (data.empty()) {
    // No data to feed.
    return true;
  }

  // The actual memory used by this parser is all of the dynamic components (body, headers, etc)
  // that are parsed and stored, but the serialised size is a good approximation to this so that is
  // what we track.
  num_received_bytes_in_current_request += data.size();
  llhttp_errno_t status =
      llhttp_execute(&impl->http_parser, reinterpret_cast<const char*>(data.data()), data.size());
  if (status != HPE_OK) {
    return false;
  }
  return true;
}

std::size_t HTTPRequestParser::NumPendingBytes() const {
  return num_received_bytes_in_current_request;
}

HTTPVerb HTTPRequestParser::MethodToVerb(std::uint8_t method) {
  switch (method) {
  case HTTP_GET:
    return HTTPVerb::GET;
  case HTTP_POST:
    return HTTPVerb::POST;
  case HTTP_HEAD:
    return HTTPVerb::HEAD;
  case HTTP_PUT:
    return HTTPVerb::PUT;
  case HTTP_OPTIONS:
    return HTTPVerb::OPTIONS;
  default:
    return HTTPVerb::UNKNOWN;
  }
}

struct HTTPResponseParser::Impl {
  llhttp_t http_parser;
  llhttp_settings_t http_settings;
};

HTTPResponseParser::HTTPResponseParser(std::function<void(const HTTPResponse&)> on_response)
: on_response(std::move(on_response)) {
  // Create the impl.
  impl = std::make_unique<Impl>();

  // Initialise the settings.
  llhttp_settings_init(&impl->http_settings);

  // Set the callbacks.
  impl->http_settings.on_header_field = [](llhttp_t* parser, const char* data,
                                           size_t length) -> int {
    HTTPResponseParser& http_parser = *static_cast<HTTPResponseParser*>(parser->data);
    http_parser.current_header_name.insert(http_parser.current_header_name.end(), data,
                                           data + length);
    return 0;
  };
  impl->http_settings.on_header_value = [](llhttp_t* parser, const char* data,
                                           size_t length) -> int {
    HTTPResponseParser& http_parser = *static_cast<HTTPResponseParser*>(parser->data);
    http_parser.current_header_value.insert(http_parser.current_header_value.end(), data,
                                            data + length);
    return 0;
  };
  impl->http_settings.on_header_value_complete = [](llhttp_t* parser) -> int {
    HTTPResponseParser& http_parser = *static_cast<HTTPResponseParser*>(parser->data);
    http_parser.current_headers.emplace(std::move(http_parser.current_header_name),
                                        std::move(http_parser.current_header_value));
    http_parser.current_header_name.clear();
    http_parser.current_header_value.clear();
    return 0;
  };
  impl->http_settings.on_headers_complete = [](llhttp_t* parser) -> int {
    HTTPResponseParser& http_parser = *static_cast<HTTPResponseParser*>(parser->data);
    // We have finished the headers for this response. Look what verb the request was made with.
    if (http_parser.expected_request_queue.empty()) {
      // We have received a response we did not expect. This is a protocol error.
      spdlog::warn("HTTP client received unexpected response. Closing the connection.");
      return HPE_USER;
    }

    // Otherwise pop out the request verb.
    HTTPVerb request_verb = http_parser.expected_request_queue.front();
    http_parser.expected_request_queue.pop_front();
    if (request_verb == HTTPVerb::HEAD) {
      // This was a HEAD request. We are therefore not expecting a body. llhttp expects a `1` value
      // when this is the case.
      return 1;
    } else {
      // This was a normal request, expect the body.
      return 0;
    }
  };
  impl->http_settings.on_body = [](llhttp_t* parser, const char* data, size_t length) -> int {
    HTTPResponseParser& http_parser = *static_cast<HTTPResponseParser*>(parser->data);

    std::uint64_t downloaded_length = 0;
    if (http_parser.next_body_file_writer) {
      // We have been instructed to download the body to a file.
      http_parser.next_body_file_writer->AddData(
          ByteSpanConst{reinterpret_cast<const std::uint8_t*>(data), length});
      downloaded_length = http_parser.next_body_file_writer->GetNumBytesWritten();
    } else {
      // Add the body to the in-memory buffer.
      http_parser.current_body.insert(http_parser.current_body.end(), data, data + length);
      downloaded_length = http_parser.current_body.size();
    }

    if (http_parser.progress_logging_name && MonotonicClock::now() >= http_parser.next_log_time) {
      // Try and load in the content-length if it is present. Note this header name is technically
      // case-insensitive but this is a best-effort estimate.
      Optional<std::uint64_t> content_length;
      auto content_length_it = http_parser.current_headers.find("Content-Length");
      if (content_length_it != http_parser.current_headers.end()) {
        if (!ParseDecimalInteger(content_length_it->second, content_length.emplace())) {
          content_length.reset();
        }
      }

      // Then log based on the expected progress.
      if (content_length && *content_length > 0) {
        // We have an estimated body length. Use that in the log.
        spdlog::info(
            "Downloading {}: {} of {} bytes ({:.2f}%)", *http_parser.progress_logging_name,
            downloaded_length, *content_length,
            static_cast<double>(downloaded_length * 100.0) / static_cast<double>(*content_length));
      } else {
        // We do not have an estimated body length.
        spdlog::info("Downloading {}: {} bytes", *http_parser.progress_logging_name,
                     downloaded_length);
      }

      http_parser.next_log_time = MonotonicClock::now() + std::chrono::seconds(5);
    }
    return 0;
  };
  impl->http_settings.on_message_complete = [](llhttp_t* parser) -> int {
    HTTPResponseParser& http_parser = *static_cast<HTTPResponseParser*>(parser->data);

    // Build the response.
    HTTPResponse response;
    response.status_code = llhttp_get_status_code(parser);
    response.headers = std::move(http_parser.current_headers);
    response.body = http_parser.current_body;
    if (http_parser.next_body_file_writer) {
      http_parser.next_body_file_writer->Close();
    }

    // Fire the callback.
    http_parser.on_response(response);

    // Then reset the pending data.
    DEBUG_ASSERT(http_parser.current_header_name.size() == 0);
    DEBUG_ASSERT(http_parser.current_header_value.size() == 0);
    http_parser.current_headers.clear();
    http_parser.current_body.clear();
    http_parser.next_body_file_writer.reset();
    return 0;
  };

  // Initialise the parser.
  llhttp_init(&impl->http_parser, HTTP_BOTH, &impl->http_settings);

  // Set the user data to point to this parser object.
  impl->http_parser.data = this;
}

HTTPResponseParser::~HTTPResponseParser() = default;

void HTTPResponseParser::ExpectResponseForRequest(HTTPVerb verb) {
  expected_request_queue.emplace_back(verb);
}

void HTTPResponseParser::Reset() {
  llhttp_reset(&impl->http_parser);
  expected_request_queue.clear();
}

bool HTTPResponseParser::FeedData(ByteSpanConst data) {
  if (data.empty()) {
    // No data to feed.
    return true;
  }

  llhttp_errno_t status =
      llhttp_execute(&impl->http_parser, reinterpret_cast<const char*>(data.data()), data.size());
  if (status != HPE_OK) {
    return false;
  }
  return true;
}

void HTTPResponseParser::EnableProgressLogging(const std::string& response_name) {
  progress_logging_name = response_name;
}

void HTTPResponseParser::DownloadNextResponseToFile(const std::string& file_name) {
  next_body_file_writer.emplace(file_name);
}

}  // namespace http
}  // namespace somnia