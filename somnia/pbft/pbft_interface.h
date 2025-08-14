#pragma once

#include "somnia/epoch/certificate.h"
#include "somnia/pbft/pbft_types.h"

namespace somnia {
namespace pbft {

enum class PbftExecutionStatus { CAN_BE_EXECUTED, CAN_NEVER_BE_EXECUTED };

// Interface by which the PBFT implementation calls out to the application layer.
struct PbftInterface {
  virtual ~PbftInterface() = default;

  // Called when the application should verify if these are valid requests. This must be
  // stateless, and should always return the same result.
  virtual bool ValidateRequests(PbftNetworkDescriptor network_descriptor,
                                Span<const RequestPayload> requests) const = 0;
  bool ValidateRequest(PbftNetworkDescriptor network_descriptor,
                       const RequestPayload& request) const {
    return ValidateRequests(network_descriptor, {&request, 1});
  }

  // Called when a request batch, at a specific sequence number, is committed. This is guaranteed to
  // be in sequence number order.
  virtual void RequestBatchCommitted(const RequestBatch& request_batch) = 0;

  // Called after every request batch in the network has been committed. This includes a receipt
  // which another node can use to fully process this network.
  virtual void NetworkFinished(const FinalisedNetworkReceipt& finalised_network_receipt) = 0;

  // Whether this request can be executed, as of the most recently committed request batch. After a
  // request is executed, this must return CAN_NEVER_BE_EXECUTED. This may be called with requests
  // that fail `ValidateRequest`.
  virtual PbftExecutionStatus GetRequestExecutionStatus(const RequestPayload& request) = 0;

  // The application layer is responsible for maintaining a pool of requests that this node will
  // propose, when it is the leader. Requests are added to this pool via `AddRequestToProposalPool`,
  // and the PBFT implementation regularly asks the application layer to give back the requests in
  // the pool.
  virtual void AddRequestToProposalPool(const RequestPayload& unvalidated_request) = 0;
  virtual std::vector<RequestPayload>
  GetRequestsToProposeFromProposalPool(PbftNetworkDescriptor network_descriptor,
                                       SequenceNumber sequence_number) = 0;

  // Whether the provided sequence number has been committed.
  //
  // This node will only vote for sequences that have a commitment. It is up
  // to the application what it chooses to use as the commitment. Somnia commits to the LedgerBlock
  // hash from N blocks prior to this sequence.
  virtual Optional<Hash> GetSequenceCommitment(PbftNetworkDescriptor network_descriptor,
                                               SequenceNumber sequence_number) = 0;

  // These are methods called to send messages to other peers.
  virtual void SendMessageToPeer(const Address& peer, const PbftMessage& message) = 0;
  virtual void SendMessageToAllPeers(const PbftMessage& message) = 0;
  virtual void FlushMessages() = 0;
};

}  // namespace pbft
}  // namespace somnia