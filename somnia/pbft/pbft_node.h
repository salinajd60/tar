#pragma once

#include "pbft_checkpoint_manager.h"
#include "pbft_committed_request_batch_manager.h"
#include "pbft_received_request_manager.h"
#include "pbft_request_sender.h"
#include "pbft_round_manager.h"
#include "pbft_view_manager.h"
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_node_context.h"
#include "somnia/pbft/pbft_node_manager_factory.h"
#include "somnia/pbft/pbft_round.h"
#include "somnia/pbft/pbft_timeout_manager.h"
#include "somnia/protocol/protocol_outgoing_router.h"
#include <memory>

namespace somnia {
namespace pbft {

// This is an implementation of Practical Byzantine Fault Tolerance, or PBFT. It uses the algorithm
// and terminology from the original PBFT paper (https://pmg.csail.mit.edu/papers/osdi99.pdf).
//
// This is the class which runs a PBFT node. It owns all sub-components, and drives them with a
// tick. The application layer can submit requests via `SendRequest` and pass in network messages
// via `ReceivedMessage`. The PBFT node is given an `PbftInterface` through which it can call out
// to the application layer; it's also given read & write access to `StorageDatabase`.
struct PbftNode : public PbftMessageSender {
  PbftNode(const PbftParameters& parameters, const PbftNetworkSetup& network_setup,
           StorageDatabase& storage_database, const crypto::PrivateKeys& our_private_keys,
           const EpochData& epoch_data, PbftInterface& interface, RealClock::time_point now,
           PbftManagerFactory manager_factory = PbftManagerFactory{});

  void SendRequest(std::vector<std::uint8_t> request);
  void ReceivedMessage(PbftMessage message);
  void Tick(RealClock::time_point now);
  // After all request batches have been committed to the interface, the application is given a
  // receipt which contains all committed request batches in the network, along with a proof of
  // commitment.
  //
  // This can be sent to another node, who can call `ApplyFinalisedNetworkReceipt` which will then
  // locally finish the network, while validating the receipt (i.e. the node does not need to trust
  // the sender).
  void ApplyFinalisedNetworkReceipt(const FinalisedNetworkReceipt& network_receipt);
  bool HasAppliedFinalisedNetworkReceipt() const;
  void ForcePbftViewTimeout();

private:
  PbftParameters parameters;
  PbftNetworkSetup network_setup;
  StorageDatabase& storage_database;
  crypto::PrivateKeys our_private_keys;
  EpochData epoch_data;
  PbftInterface& interface;
  RealClock::time_point current_time;
  PbftManagerFactory manager_factory;
  std::unique_ptr<PbftRoundManager> round_manager;
  std::unique_ptr<PbftViewManager> view_manager;
  std::unique_ptr<PbftCheckpointManager> checkpoint_manager;
  std::unique_ptr<PbftRequestSender> request_sender;
  std::unique_ptr<PbftTimeoutManager> timeout_manager;

  PbftPersistentState persistent_state{network_setup, storage_database};

  PbftReceivedRequestManager received_request_manager{
      parameters, network_setup, interface, *this, our_private_keys.GetAddress(), epoch_data};

  PbftCommittedRequestBatchManager committed_request_batch_manager{
      parameters, network_setup, our_private_keys.GetAddress(), interface,
      *this,      epoch_data,    received_request_manager,      current_time};

  std::vector<std::unique_ptr<ThreadUnsafeCounterMetric<std::uint64_t>>> sent_messages_metrics;
  std::vector<std::unique_ptr<ThreadUnsafeCounterMetric<std::uint64_t>>> received_messages_metrics;
  RealClock::time_point next_proposal_time = {};

  void TryProposeRequestBatch();
  void ReceivedMessage(RequestMessage message);
  void ReceivedMessage(PrePrepareMessage message);
  void ReceivedMessage(PrepareMessage message);
  void ReceivedMessage(CommitMessage message);
  void ReceivedMessage(CheckpointMessage message);
  void ReceivedMessage(BroadcastViewChangeMessage message);
  void ReceivedMessage(LeaderViewChangeMessage message);
  void ReceivedMessage(NewViewMessage message);
  void ReceivedMessage(CheckpointQuorumCertificate message);
  void ReceivedMessage(FetchMissingRequestsResourceSystemMessage message);
  virtual void SendMessageToPeer(const Address& peer, const PbftMessage& message) override;
  virtual void SendMessageToAllPeers(const PbftMessage& message) override;
};

}  // namespace pbft
}  // namespace somnia