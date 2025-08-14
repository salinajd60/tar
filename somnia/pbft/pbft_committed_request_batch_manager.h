#pragma once

#include "pbft_received_request_manager.h"
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_interface.h"

namespace somnia {
namespace pbft {

// The `PbftCommittedRequestBatchManager` receives committed request batches from the
// PbftCheckpointManager, but the checkpoint manager may also "skip" request batches when it gets a
// checkpoint later than what it has locally committed.
//
// When this happens, the `PbftCommittedRequestBatchManager` will fetch the missing request batches
// from the network, so that the application layer is guaranteed to receive all request batches in
// order. This class is what ends up calling the interface.
struct PbftCommittedRequestBatchManager : ResourceSystemBase::ResourceSystemMessageSender {
  PbftCommittedRequestBatchManager(const PbftParameters& parameters,
                                   const PbftNetworkSetup& network_setup,
                                   const Address& our_address, PbftInterface& interface,
                                   PbftMessageSender& message_sender, const EpochData& epoch_data,
                                   PbftReceivedRequestManager& received_request_manager,
                                   RealClock::time_point now);
  NON_COPYABLE_OR_MOVABLE(PbftCommittedRequestBatchManager);

  void Initialise(struct PbftRequestSender& in_request_sender,
                  struct PbftTimeoutManager& in_timeout_manager);

  // This is guaranteed to be in sequence number order.
  void RequestBatchCommitted(const RequestBatch& request_batch,
                             const Hash& cumulative_request_batch_hash);
  // After this call, the next call to RequestBatchCommitted will be from `sequence_number + 1`.
  void SkipToRequestBatch(SequenceNumber sequence_number,
                          const Hash& cumulative_request_batch_hash);
  // Called when we receive the checkpoint quorum for the last request batch in the network.
  void ReceivedFinalCheckpointCertificate(
      const CheckpointQuorumCertificate& checkpoint_quorum_certificate);
  // When this is true, calls to the interface such as `GetCurrentNonceOfRequestChannel` will
  // reflect the state of the world as of the most recent request batch passed to this class.
  bool InterfaceHasExecutedMostRecentlyCommittedRequestBatch() const;
  // This will use the given receipt to commit all request batches to the interface. The caller is
  // responsible for making sure `network_receipt` is valid.
  void ApplyFinalisedNetworkReceipt(const FinalisedNetworkReceipt& network_receipt);
  bool HasAppliedFinalisedNetworkReceipt() const;
  bool HasFinishedNetworkInInterface() const;
  void Tick(RealClock::time_point now);
  void ReceivedResourceSystemMessage(FetchMissingRequestsResourceSystemMessage message);

private:
  struct InFlightFetch {
    SequenceNumber from_sequence_number;
    SequenceNumber to_sequence_number;
    Hash from_cumulative_request_batch_hash;
    Hash to_cumulative_request_batch_hash;
  };

  struct CommittedRequestBatch {
    RequestBatch request_batch;
    Hash cumulative_request_batch_hash;
  };

  PbftParameters parameters;
  PbftNetworkSetup network_setup;
  Address our_address;
  PbftInterface& interface;
  PbftMessageSender& message_sender;
  PbftReceivedRequestManager& received_request_manager;
  struct PbftRequestSender* request_sender;
  struct PbftTimeoutManager* timeout_manager;
  EpochData epoch_data;
  FetchMissingRequestsResourceSystem fetch_missing_requests_resource_system;
  OrderedMap<SequenceNumber, CommittedRequestBatch> committed_request_batches;
  OrderedMap<SequenceNumber, InFlightFetch> in_flight_fetches;
  SequenceNumber next_sequence_number_to_be_committed = 0;
  Hash current_cumulative_request_batch_hash = ZeroHash();
  SequenceNumber next_sequence_number_to_send_to_interface = 0;
  Optional<CheckpointQuorumCertificate> final_checkpoint_certificate;
  bool has_applied_finalised_network_receipt = false;
  bool has_finished_network_in_interface = false;
  bool is_initialised = false;

  void TrySendRequestBatchesToInterface();
  virtual void SendMessageToPeer(const Address& peer,
                                 ResourceSystemBase::ResourceSystemMessage message) override;
  virtual void SendMessageToPeers(const std::vector<Address>& peers,
                                  ResourceSystemBase::ResourceSystemMessage message) override;
  virtual void
  BroadcastMessageToAllPeers(ResourceSystemBase::ResourceSystemMessage message) override;
};

}  // namespace pbft
}  // namespace somnia