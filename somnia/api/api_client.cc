#include "somnia/api/api_client.h"
#include "api_encoding_impl.h"
#include "somnia/api/api_client.impl.h"
#include "somnia/api/handlers/api_subscriptions.h"
#include "somnia/api/handlers/eth_api_handlers.h"
#include "somnia/api/handlers/somnia_api_handlers.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/json_encoding.h"
#include "somnia/state/transaction_encoding.h"

namespace somnia::api {

APIClient::APIClient(const APIClientParameters& parameters, event_loop::EventLoop& event_loop,
                     const std::string& rpc_websocket_url)
: parameters{parameters}, event_loop{event_loop}, websocket_client{event_loop, rpc_websocket_url} {
  // The API sends JSON over websocket, so we want to send TEXT frames.
  websocket_client.EnableTextFrames(true);

  // Add a repeated timer for timeout checks.
  timeout_timer =
      event_loop::Timer::CreateRepeatedTimer(event_loop, std::chrono::seconds(1), [this]() {
        // Collect all requests which have timed out. We fire the callback outside of iterating
        // through in_flight_requests, as the response callbacks could themselves modify that map.
        std::vector<std::uint64_t> timed_out_requests;
        for (auto& [request_id, in_flight_request] : in_flight_requests) {
          if (MonotonicClock::now() >=
              in_flight_request.start_time + this->parameters.rpc_timeout) {
            // Request has timed out.
            timed_out_requests.emplace_back(request_id);
          } else {
            // This request has not timed out, and the requests are ordered by their request ID, and
            // therefore their submission, so we know all future requests in this loop have also not
            // timed out.
            break;
          }
        }

        // Process timed out requests.
        for (std::uint64_t request_id : timed_out_requests) {
          // Pull out the response callback and encoded request (latter is handy for debugging).
          InFlightRequest& in_flight_request = in_flight_requests.at(request_id);
          std::string encoded_request = std::move(in_flight_request.encoded_request);
          auto response_callback = std::move(in_flight_request.on_response_callback);

          // And fire the response with the timeout error.
          response_callback(encoded_request, RPCError{this->parameters.rpc_timeout_error_message});
          in_flight_requests.erase(request_id);
        }
      });

  websocket_client.SetMessageHandler([this](ByteSpanConst encoded_message) {
    // Do a partial read to pull out the response ID.
    JSONResponseHeader response_header;
    if (json::TryDeserialiseJSON(ByteSpanToStringView(encoded_message), response_header)) {
      // Parsing the response header succeeded. Find the response callback.
      auto in_flight_request_it = in_flight_requests.find(response_header.id);
      if (in_flight_request_it == in_flight_requests.end()) {
        spdlog::debug("APIClient received response for unexpected ID {}", response_header.id);
        return;
      }

      // Pull out the response callback and encoded request (latter is handy for debugging).
      std::string encoded_request = std::move(in_flight_request_it->second.encoded_request);
      auto response_callback = std::move(in_flight_request_it->second.on_response_callback);

      // Then erase it.
      in_flight_requests.erase(in_flight_request_it);

      // And fire the response callback.
      response_callback(encoded_request, ByteSpanToStringView(encoded_message));
      return;
    }

    // Parsing the message as a response failed, but this could be a subscription event, which is
    // formatted the same as a request. Try and parse the event header.
    JSONSubscriptionEventHeader subscription_event_header;
    if (json::TryDeserialiseJSON(ByteSpanToStringView(encoded_message),
                                 subscription_event_header)) {
      // This is a valid subscription event message. Look up the subscription.
      auto callback_it =
          active_subscription_callbacks.find(subscription_event_header.params.subscription);
      if (callback_it == active_subscription_callbacks.end()) {
        spdlog::warn("Received subscription event for unknown subscription {}",
                     subscription_event_header.params.subscription.val());
        return;
      }

      // And fire the subscription callback.
      callback_it->second(ByteSpanToStringView(encoded_message));
      return;
    }

    // This is not a response or a subscription event. Try and parse it as a non-subscription event
    // header.
    JSONEventHeader event_header;
    if (json::TryDeserialiseJSON(ByteSpanToStringView(encoded_message), event_header)) {
      // This is a non subscription event. Look up the non subscription event handlers for this
      // method.
      auto callback_it = non_subscription_event_handlers.find(event_header.method);
      if (callback_it == non_subscription_event_handlers.end()) {
        spdlog::warn("Received non-subscription event for unknown method name {}",
                     event_header.method);
        return;
      }

      // Fire each of the callbacks for this event method.
      for (const auto& callback : callback_it->second) {
        callback(event_header.params);
      }
      return;
    }

    // This message is also not a valid event. This is an error.
    spdlog::warn("Invalid received message to APIClient: {}",
                 ByteSpanToStringView(encoded_message));
  });
}

void APIClient::FailAllInFlightRequests(const RPCError& rpc_error) {
  // Collect all request IDs in a separate loop, as RPC callbacks can themselves attempt to send
  // more RPCs and modify `in_flight_requests`. In that case, the created RPC is considered created
  // after this call and will not be failed.
  std::vector<std::uint64_t> request_ids_to_fail;
  for (const auto& [request_id, _] : in_flight_requests) {
    request_ids_to_fail.emplace_back(request_id);
  }

  // Then fail each in-flight request, removing each one from the map.
  for (std::uint64_t request_id : request_ids_to_fail) {
    InFlightRequest& request = in_flight_requests.at(request_id);
    request.on_response_callback(request.encoded_request, rpc_error);
    in_flight_requests.erase(request_id);
  }
}

event_loop::TcpConnectionStatus APIClient::GetConnectionStatus() const {
  return websocket_client.GetConnectionStatus();
}

void APIClient::GetNetVersion(std::function<void(RPCResult<uint256>)> on_response) {
  RunRequest<APINetVersionRPCHandler>({}, [on_response = std::move(on_response)](auto response) {
    on_response(response.map([](auto quantity) -> uint256 { return quantity.val(); }));
  });
}

void APIClient::CreateTransactionSubscription(
    std::string_view subscription_name,
    APIFinishedTransactionsSubscriptionHandler::Parameters parameters,
    std::function<void(RPCResult<SubscriptionId>)> on_started,
    std::function<void(APIFinishedTransactionsSubscriptionHandler::Event)> on_event) {
  CreateSubscription<APIFinishedTransactionsSubscriptionHandler::Parameters,
                     APIFinishedTransactionsSubscriptionHandler::Event>(
      subscription_name, std::move(parameters), std::move(on_started), std::move(on_event));
}

void APIClient::CreateNewHeadSubscription(
    std::function<void(RPCResult<SubscriptionId>)> on_started,
    std::function<void(APINewHeadsSubscriptionHandler::Event)> on_event) {
  CreateSubscription<NoRequestParameters, APINewHeadsSubscriptionHandler::Event>(
      "newHeads", {}, std::move(on_started), std::move(on_event));
};

template <typename Event>
struct JSONEventParams {
  Event result;
};

template <typename Event>
struct JSONEventPayload {
  JSONEventParams<Event> params;
};

template <typename Parameters, typename Event>
void APIClient::CreateSubscription(std::string_view subscription_name,
                                   Parameters subscription_parameters,
                                   std::function<void(RPCResult<SubscriptionId>)> on_started,
                                   std::function<void(Event)> on_event) {
  // Serialise the parameters.
  static thread_local std::string encoded_parameters;
  json::SerialiseJSON(subscription_parameters, encoded_parameters);

  // Run the subscription request.
  APISubscribeRPCHandler::Request request = {subscription_name, encoded_parameters};
  RunRequest<APISubscribeRPCHandler>(
      std::move(request),
      [this, on_started = std::move(on_started),
       on_event = std::move(on_event)](RPCResult<APISubscribeRPCHandler::Response> response) {
        if (response) {
          // This response succeeded, meaning we have started a new
          // subscription. Create a subscription event callback.
          active_subscription_callbacks[response->val()] =
              [on_event = std::move(on_event)](std::string_view encoded_event) {
                JSONEventPayload<Event> event;
                if (!json::TryDeserialiseJSON(encoded_event, event)) {
                  // The event was invalid.
                  spdlog::warn("APIClient received invalid event {}", encoded_event);
                  return;
                }

                on_event(std::move(event.params.result));
              };
        } else {
          spdlog::warn("Failed to create subscription: {}", response.error().error);
        }

        // And forward the started message.
        on_started(response.map([](auto r) -> SubscriptionId { return r.val(); }));
      });
}

void APIClient::CancelSubscription(SubscriptionId subscription_id) {
  // Run an eth_unsubscribe RPC.
  APIUnsubscribeRPCHandler::Request request = {json::Quantity(subscription_id)};
  RunRequest<APIUnsubscribeRPCHandler>(request, [this, subscription_id](RPCResult<bool> response) {
    // Remove our local subscription callback, if it exists.
    active_subscription_callbacks.erase(subscription_id);

    if (!response) {
      spdlog::warn("Error unsubscribing from API client subscription: {}", response.error().error);
      return;
    }

    if (!*response) {
      spdlog::warn("Attempt to unsubscribe from invalid subscription.");
      return;
    }
  });
}

void APIClient::SendEncodedRequest(std::string encoded_request,
                                   std::function<void(RPCResult<std::string_view>)> on_response) {
  // Create an in flight request to keep track of this request.
  std::uint64_t request_id = next_request_id++;
  InFlightRequest& in_flight_request = in_flight_requests[request_id];
  in_flight_request.encoded_request = std::move(encoded_request);

  // Register a response callback for this request ID.
  in_flight_request.on_response_callback = [on_response = std::move(on_response)](
                                               std::string_view encoded_request,
                                               RPCResult<std::string_view> response_result) {
    on_response(response_result);
  };

  // Record the start time.
  in_flight_request.start_time = MonotonicClock::now();

  // And send this request down the websocket client.
  websocket_client.SendMessage(StringViewToByteSpan(in_flight_request.encoded_request));
}

TransactionId
APIClient::SubmitNonBatchedTransaction(ByteSpanConst encoded_transaction_bundle,
                                       std::function<void(RPCResult<Hash>)> on_submitted) {
  // Send the transaction via eth_sendRawTransaction.
  RunRequest<APISubmitEthereumTransactionRPCHandler>(
      {json::HexEncodedBytes::FromSpan(encoded_transaction_bundle)}, std::move(on_submitted));

  // And return the transaction ID.
  return TransactionBundleDecoder::GetSingleTransactionId(encoded_transaction_bundle);
}

void APIClient::SubmitBatchedTransaction(const mempool::BatchedTransactionData& request,
                                         std::function<void(RPCResult<void>)> on_response) {
  // Serialise the request.
  ByteSpanConst serialised_request = smash::SerialiseToBuffer(request);

  // And submit the request to send this transaction.
  RunRequest<APISubmitBatchedTransactionRPCHandler>(
      json::HexEncodedBytes::FromSpan(serialised_request), [on_response](RPCResult<bool> response) {
        if (response) {
          on_response(ResultOk{});
        } else {
          on_response(response.error());
        }
      });
}

void APIClient::SubmitMerkleBatchSignature(const mempool::SignMerkleRootResponse& response) {
  // Serialise the response.
  ByteSpanConst serialised_request = smash::SerialiseToBuffer(response);
  RunRequest<APISubmitMerkleBatchSignatureRPCHandler>(
      json::HexEncodedBytes::FromSpan(serialised_request), [](RPCResult<bool> response) {
        if (!response) {
          spdlog::warn("Failed to submit somnia merkle batch: {}", response.error().error);
          return;
        }
      });
}

void APIClient::GetCurrentAccountNonce(const Address& address,
                                       std::function<void(RPCResult<std::uint64_t>)> on_result) {
  RunRequest<APITransactionCountRPCHandler>(
      {address, BlockLabel::LatestBlockLabel()},
      [on_result = std::move(on_result)](RPCResult<json::Quantity<std::uint64_t>> response) {
        if (response) {
          on_result(response->value);
        } else {
          on_result(response.error());
        }
      });
}

void APIClient::IsNodeReady(std::function<void(RPCResult<bool>)> on_result) {
  RunRequest<APIIsReadyRPCHandler>({}, std::move(on_result));
}

RPCResult<APIEthTransactionReceipt>
APIClient::BlockingSendTransaction(const ChainParameters& chain_parameters,
                                   const ecdsa::PrivateKey& private_key,
                                   TransactionView transaction) {
  // Get the current account nonce.
  std::uint64_t account_nonce = TRY(BlockingRunRequest<APITransactionCountRPCHandler>(
      {transaction.from, BlockLabel::LatestBlockLabel()}));

  // And update the transaction.
  transaction.nonce = account_nonce;

  // Get the current gas price.
  uint256 gas_price = TRY(BlockingRunRequest<APIGasPriceRPCHandler>({}));

  // And update the transaction to use double this as the limit, in case the price changes.
  transaction.gas_price_limit = gas_price * 2;

  // Encode and sign the transaction.
  std::vector<std::uint8_t> encoded_transaction;
  TransactionBundleEncoder::EncodeAndSignSingleTransaction(chain_parameters, transaction,
                                                           private_key, encoded_transaction);

  // Then send it, blocking on the successful submission.
  TransactionId transaction_id = TRY(BlockingRunRequest<APISubmitEthereumTransactionRPCHandler>(
      {json::HexEncodedBytes::FromSpan(encoded_transaction)}));

  // Then wait until we have a receipt.
  auto expiry_time = MonotonicClock::now() + parameters.receipt_timeout;
  while (MonotonicClock::now() < expiry_time) {
    std::optional<APIEthTransactionReceipt> receipt =
        TRY(BlockingRunRequest<APIGetTransactionReceiptRPCHandler>({transaction_id}));
    if (receipt) {
      return *receipt;
    }

    // Try again in one second.
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }

  return RPCError{parameters.rpc_timeout_error_message};
}

}  // namespace somnia::api
