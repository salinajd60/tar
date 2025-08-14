#pragma once

#include "pbft_interface.h"
#include "pbft_persistent_state.h"
#include "somnia/crypto/crypto.h"
#include "somnia/epoch/certificate.h"
#include "somnia/epoch/epoch_manager.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/metrics.h"
#include "somnia/pbft/pbft_node_context.h"
#include "somnia/pbft/pbft_round.h"
#include "somnia/pbft/pbft_types.h"

namespace somnia {
namespace pbft {

// The `PbftRoundManager` holds all of the active rounds, and is responsible for progressing the
// current rounds via `TickRound`.
//
// Other components call methods on this manager in order to retrieve `PbftRound`s.
//
// Some methods are virtual so that they can be overridden to test Byzantine behaviour.
struct PbftRoundManager {
  PbftRoundManager(PbftNodeContext& context);
  void Initialise(struct PbftViewManager& view_manager,
                  struct PbftCheckpointManager& checkpoint_manager);

  virtual ~PbftRoundManager() = default;
  NON_COPYABLE_OR_MOVABLE(PbftRoundManager)

  void Tick(RealClock::time_point now);
  PbftRound& GetRound(ViewNumber view_number, SequenceNumber sequence_number);
  void FreeAllRoundsBelowSequenceNumber(SequenceNumber sequence_number);
  bool HasRound(ViewNumber view_number, SequenceNumber sequence_number);
  Optional<PbftRound&> GetHighestRoundWhere(SequenceNumber sequence_number,
                                            FunctionView<bool(const PbftRound&)> predicate);
  // This will return true if sequence numbers >= `sequence_number` have no persistent state.
  bool AllFutureSequenceNumbersHaveNoState(SequenceNumber sequence_number) const;
  void TryProposeRequestBatch();

  virtual void ReceivedPrePrepareMessage(PrePrepareMessage message);
  virtual void ReceivedPrepareMessage(PrepareMessage message);
  virtual void ReceivedCommitMessage(CommitMessage message);

protected:
  // These will see if the node needs to, and can, broadcast PBFT messages. They use the validation
  // methods below to make sure that it is safe to do so.
  virtual bool TryBroadcastPrePrepareMessage(PbftRound& round);
  virtual bool TryBroadcastPrepareMessage(PbftRound& round);
  virtual bool TryBroadcastCommitMessage(PbftRound& round);

  // These encode the rules required to determine if the node can send the appropriate messages.
  bool CanSendPrePrepareMessage(const PbftRound& round) const;
  bool CanSendPrepareMessage(const PbftRound& round) const;
  bool CanSendCommitMessage(const PbftRound& round) const;

  void FillRequestBatchForRound(PbftRound& round) const;

  PbftParameters parameters;
  const PbftNetworkSetup network_setup;
  crypto::PrivateKeys our_private_keys;
  PbftInterface& interface;
  PbftMessageSender& message_sender;
  struct PbftViewManager* view_manager = nullptr;
  struct PbftCheckpointManager* checkpoint_manager = nullptr;
  PbftPersistentState& persistent_state;
  OrderedMap<SequenceNumber, OrderedMap<ViewNumber, std::unique_ptr<PbftRound::TransientState>>>
      rounds_transient_state;
  EpochData epoch_data;
  RealClock::time_point current_time{};
  bool is_initialised = false;

  Optional<SequenceNumber> TryGetNewSequenceNumberToPropose();

  PbftRound::TransientState& GetRoundTransientState(ViewNumber view_number,
                                                    SequenceNumber sequence_number);
};

}  // namespace pbft
}  // namespace somnia