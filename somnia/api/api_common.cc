#include "somnia/api/api_common.h"

namespace somnia::api {

std::string RequestDetails::GetRequestId() const {
  return fmt::format("{}-{}-{}", protocol, connection_id, request_index);
}

}  // namespace somnia::api
