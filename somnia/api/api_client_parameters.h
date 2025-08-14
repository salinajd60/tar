#pragma once

#include <chrono>

namespace somnia {

namespace api {

struct APIClientParameters {
  // The amount of time the client will wait for an RPC response before timing out.
  std::chrono::milliseconds rpc_timeout = std::chrono::seconds(10);
  // The amount of time the client will wait for a transaction receipt after sending a transaction.
  std::chrono::milliseconds receipt_timeout = std::chrono::minutes(5);
  // The RPC error message returned on timeout
  std::string rpc_timeout_error_message = "timeout";
};

}  // namespace api

}  // namespace somnia
