#pragma once

#include "somnia/api/api_common.h"
#include "somnia/api/api_encoding.h"
#include "somnia/api/api_host_interface.h"
#include "somnia/api/api_shared_resources.h"
#include "somnia/api/handlers/somnia_api_types.h"
#include "somnia/lib/json.h"
#include "somnia/parameters/parameters.h"
#include "somnia/storage/storage_database.h"

namespace somnia::api {

struct APIIsReadyRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_isReady";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = bool;

  APIIsReadyRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APIIsReadyWithErrorCodeHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_isReadyWithErrorCode";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  using Request = NoRequestParameters;
  using Response = bool;

  APIIsReadyWithErrorCodeHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APIConnectToPeerRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_connectToPeer";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kProtected = true;

  struct Request {
    Address address;
    std::string hostname;
    std::uint16_t protocolPort;
    std::uint16_t dataPort;
  };

  using Response = bool;

  APIConnectToPeerRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails, Request, std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APISubmitBatchedTransactionRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_submitBatchedTransaction";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kRequiresNodeReady = true;
  static constexpr bool kHasEvents = true;
  static constexpr std::string_view kEventMethodName = "somnia_batchedTransaction";

  // This is a smash encoded `mempool::BatchedTransactionData`.
  using Request = json::HexEncodedBytes;
  // This is always set to true if the response was not an error.
  using Response = bool;
  // This is a smash encoded `mempool::SignMerkleRootRequest`.
  using Event = json::HexEncodedBytes;

  APISubmitBatchedTransactionRPCHandler(const ChainParameters& chain_parameters,
                                        APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response,
                     std::function<void(Event)> on_event);

private:
  ChainParameters chain_parameters;
  APISharedResources& shared_resources;
};

struct APISubmitMerkleBatchSignatureRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_submitMerkleBatchSignature";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;

  // This is a smash serialised `mempool::SignMerkleRootResponse`.
  using Request = json::HexEncodedBytes;
  // This is always set to true if the response was not an error.
  using Response = bool;

  APISubmitMerkleBatchSignatureRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

// This is an RPC handler used to benchmark handlers.
struct APIByteStringBenchmarkRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_byteStringBenchmark";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;
  static constexpr bool kProtected = true;

  using Request = json::HexEncodedBytes;
  using Response = json::HexEncodedBytes;

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
};

struct APICreateTransactionLogRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_createTransactionLog";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;
  static constexpr bool kProtected = true;

  using Request = json::TupleOrFirstItem<BlockLabel, BlockLabel>;
  using Response = std::string;

  APICreateTransactionLogRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

struct APINodePublicKeys : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_nodePublicKeys";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::FAST;

  using Request = NoRequestParameters;
  using Response = EpochNodePublicKeys;

  APINodePublicKeys(crypto::PublicKeys node_public_keys);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response) const;

private:
  Response baked_response;
};

struct APIDumpMemoryRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_dumpMemory";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;
  static constexpr bool kProtected = true;

  using Request = NoRequestParameters;
  using Response = std::string;

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);
};

struct APIGetSomniaBlockByHashRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_getBlockByHash";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;

  using Request = json::TupleOrFirstItem<Hash>;
  using Response = std::optional<APISomniaLedgerBlock>;

  APIGetSomniaBlockByHashRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  APISharedResources& shared_resources;
};

struct APIGetSomniaBlockByNumberRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_getBlockByNumber";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::MEDIUM;

  using Request = json::TupleOrFirstItem<BlockLabel>;
  using Response = std::optional<APISomniaLedgerBlock>;

  APIGetSomniaBlockByNumberRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

  // Proxy the request if we do not have the block locally, in which case we have returned a
  // std::nullopt.
  static bool LocalResponseShouldGetProxied(const RPCResult<Response>& response) {
    return response && !response->has_value();
  }

private:
  APISharedResources& shared_resources;
};

struct APIGetStatisticsRPCHandler : APIHandlerBase {
  static constexpr std::string_view kMethodName = "somnia_getStatistics";
  static constexpr APIRPCSpeed kSpeedClass = APIRPCSpeed::SLOW;

  using Request = std::tuple<BlockLabel, BlockLabel>;
  using Response = APISomniaChainStatistics;

  APIGetStatisticsRPCHandler(APISharedResources& shared_resources);

  void HandleRequest(RequestDetails request_details, Request request,
                     std::function<void(RPCResult<Response>)> on_response);

private:
  APISharedResources& shared_resources;
};

}  // namespace somnia::api