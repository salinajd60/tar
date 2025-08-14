#pragma once

#include "somnia/api/api_common.h"
#include "somnia/lib/logging.h"
#include "somnia/parameters/parameters.h"

namespace somnia::api {

// This is the `callTracer` Ethereum tracer. Geth's implementation is in eth/tracers/call.go.
struct APICallTracer : public ExecutionTracer {
  // This struct represents the `callLog` struct in Geth's call.go.
  struct JSONCallLog {
    Address address;
    std::vector<Hash> topics;
    json::HexEncodedBytes data;
    json::Quantity<std::uint64_t> position;
  };

  // This struct represents the `callFrame` struct in Geth's call.go.
  struct JSONCallFrame {
    std::string type;
    Address from;
    json::Quantity<std::uint64_t> gas;
    json::Quantity<std::uint64_t> gasUsed;
    std::optional<Address> to;
    json::HexEncodedBytes input;
    json::HexEncodedBytes output;
    std::optional<std::string> error;
    std::optional<std::string> revertReason;
    json::Quantity<uint256> value;
    std::vector<JSONCallLog> logs;
    // These are the subcalls made from this call.
    std::vector<std::unique_ptr<JSONCallFrame>> calls;
  };

  virtual void PreCallFrame(const ExecutionResourceManager& resource_manager,
                            const EvmCallFrameRequest& request) override {
    // Create the JSONCallFrame object for this call frame.
    JSONCallFrame call_frame;
    call_frame.from = request.GetCaller();
    call_frame.gas = resource_manager.GetGasRemaining();
    call_frame.input = json::HexEncodedBytes::FromSpan(request.GetCallData());
    if (request.GetType() == EvmCallFrameRequest::Type::CREATE_CONTRACT) {
      call_frame.to.reset();
    } else {
      call_frame.to = request.GetAccountUsedForCode();
    }
    call_frame.value = request.GetValue();
    switch (request.GetType()) {
    case EvmCallFrameRequest::Type::BLS_LINK:
      call_frame.type = "BLS_LINK";
      break;
    case EvmCallFrameRequest::Type::CALL:
      call_frame.type = "CALL";
      break;
    case EvmCallFrameRequest::Type::DELEGATE_CALL:
      call_frame.type = "DELEGATECALL";
      break;
    case EvmCallFrameRequest::Type::CALL_CODE:
      call_frame.type = "CALLCODE";
      break;
    case EvmCallFrameRequest::Type::STATIC_CALL:
      call_frame.type = "STATICCALL";
      break;
    case EvmCallFrameRequest::Type::CREATE_CONTRACT:
      call_frame.type = "CREATE";
      break;
    }

    if (!root_call_frame) {
      // This is the first call frame. Create it.
      root_call_frame.emplace(std::move(call_frame));

      // And add a pointer to this call frame to the call stack.
      call_frame_stack.emplace_back(&*root_call_frame);
    } else {
      // This is a nested call. Add it to the current top of the call stack.
      RELEASE_ASSERT(!call_frame_stack.empty());
      call_frame_stack.back()->calls.emplace_back(
          std::make_unique<JSONCallFrame>(std::move(call_frame)));

      // And add a pointer to this to the call frame stack.
      call_frame_stack.emplace_back(call_frame_stack.back()->calls.back().get());
    }
  }

  virtual void PostCallFrame(const ExecutionResourceManager& resource_manager,
                             const EvmCallFrameResult& execution_result) override {
    // Fill in the result information for the top call frame in the stack.
    RELEASE_ASSERT(!call_frame_stack.empty());
    JSONCallFrame& call_frame = *call_frame_stack.back();
    call_frame.gasUsed = resource_manager.GetTotalGasConsumed();
    call_frame.output = json::HexEncodedBytes::FromSpan(execution_result.data);

    // Add the error.
    if (execution_result.status != EvmExecutionStatus::SUCCESS) {
      call_frame.error = fmt::format("{}", execution_result.status);
    }

    // Add the revert reason if it exists in the data.
    call_frame.revertReason.emplace();
    if (!SolidityABIDecoding::DecodeSolidityRevert(execution_result.data,
                                                   *call_frame.revertReason)) {
      call_frame.revertReason.reset();
    }

    // If a contract was created (should only happen in CREATE frames), set 'to' to the new address.
    if (call_frame.type == "CREATE" && execution_result.created_contract_address.has_value()) {
      call_frame.to.emplace(*execution_result.created_contract_address);
    }

    // And pop it from the call frame stack.
    call_frame_stack.pop_back();
  }

  virtual void LogAdded(const EvmTransactionLog& log) override {
    // Create the JSON call log.
    JSONCallLog call_log;
    call_log.address = log.address;
    call_log.data = json::HexEncodedBytes::FromSpan(log.data);
    call_log.topics = {log.topics.begin(), log.topics.end()};
    call_log.position = call_frame_stack.back()->calls.size();

    // And add it to the current call frame.
    RELEASE_ASSERT(!call_frame_stack.empty());
    call_frame_stack.back()->logs.emplace_back(std::move(call_log));
  }

  // This call frame contains all nested call frames. This can be JSON serialised into the output
  // for the callTracer.
  //
  // This can only be consumed as it is move-only due to the unique pointer nested calls. This must
  // only be called once.
  JSONCallFrame ConsumeResult() {
    RELEASE_ASSERT(root_call_frame);
    RELEASE_ASSERT(call_frame_stack.empty());
    return std::move(*root_call_frame);
  }

  bool RanAnyCallFrame() const {
    return root_call_frame.has_value();
  }

private:
  // This stores all call frames, and owns all of the nested call frames.
  Optional<JSONCallFrame> root_call_frame;
  // This is the current call stack, pointing to `JSONCallFrame` objects inside the nested struct in
  // `root_call_frame`.
  std::vector<JSONCallFrame*> call_frame_stack;
};

}  // namespace somnia::api