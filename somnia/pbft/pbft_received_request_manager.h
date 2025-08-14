#pragma once

#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_round.h"

namespace somnia {
namespace pbft {

struct PbftReceivedRequestManager {
  PbftReceivedRequestManager(const PbftParameters& parameters,
                             const PbftNetworkSetup& network_setup, PbftInterface& interface,
                             PbftMessageSender& message_sender, const Address& our_address,
                             const EpochData& epoch_data);
  NON_COPYABLE_OR_MOVABLE(PbftReceivedRequestManager)

  void Initialise(struct PbftRoundManager& round_manager, struct PbftViewManager& view_manager,
                  struct PbftCommittedRequestBatchManager& committed_request_batch_manager,
                  struct PbftTimeoutManager& timeout_manager);

  void ReceivedRequest(const RequestPayload& request_payload);
  void RequestBatchCommitted(const RequestBatch& request_batch);
  void OnViewChanged();
  void Tick(RealClock::time_point now);

private:
  struct RequestTimeout {
    // This request may not be valid.
    RequestPayload request;
    RealClock::time_point expiry_time;
  };

  PbftParameters parameters;
  PbftNetworkSetup network_setup;
  PbftInterface& interface;
  PbftMessageSender& message_sender;
  Address our_address;
  EpochData epoch_data;
  struct PbftViewManager* view_manager = nullptr;
  struct PbftRoundManager* round_manager = nullptr;
  struct PbftCommittedRequestBatchManager* committed_request_batch_manager = nullptr;
  struct PbftTimeoutManager* timeout_manager = nullptr;
  RealClock::time_point current_time{};
  OrderedMap<Hash, RequestTimeout> request_timeouts;
  bool is_initialised = false;

  void ProcessRequestTimeouts();
  void TryAddRequestTimeout(const RequestPayload& request_payload);
};

}  // namespace pbft
}  // namespace somnia