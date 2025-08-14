#include "somnia/consensus/consensus_manager.h"

#include "consensus_data_chain_manager.h"
#include "somnia/consensus/consensus_transaction.h"
#include "somnia/pbft/pbft_interface.h"
#include "somnia/pbft/pbft_node.h"

#include <cstdint>

namespace somnia {

inline GaugeMetric<std::uint64_t> kCurrentEpochNumber{"current_epoch_number"};
inline GaugeMetric<std::uint64_t> kCurrentEpochSize{"current_epoch_size"};
inline GaugeMetric<std::uint64_t> kIsInCurrentEpoch{"in_current_epoch"};

// This is the consensus manager's PBFT interface implementation.
struct ConsensusManagerPbftInterface : public pbft::PbftInterface {
  ConsensusManagerPbftInterface(ConsensusManager& manager) : manager{manager} {}

  virtual bool ValidateRequests(pbft::PbftNetworkDescriptor network_descriptor,
                                Span<const pbft::RequestPayload> requests) const override;
  virtual void RequestBatchCommitted(const pbft::RequestBatch& request_batch) override;
  virtual void
  NetworkFinished(const pbft::FinalisedNetworkReceipt& finalised_network_receipt) override;
  virtual pbft::PbftExecutionStatus
  GetRequestExecutionStatus(const pbft::RequestPayload& request) override;
  virtual void AddRequestToProposalPool(const pbft::RequestPayload& unvalidated_request) override;
  virtual std::vector<pbft::RequestPayload>
  GetRequestsToProposeFromProposalPool(pbft::PbftNetworkDescriptor network_descriptor,
                                       SequenceNumber sequence_number) override;
  virtual Optional<Hash> GetSequenceCommitment(const pbft::PbftNetworkDescriptor network_descriptor,
                                               const SequenceNumber sequence_number) override;
  virtual void SendMessageToPeer(const Address& peer, const pbft::PbftMessage& message) override;
  virtual void SendMessageToAllPeers(const pbft::PbftMessage& message) override;
  void FlushMessages() override;

private:
  ConsensusManager& manager;
};

ConsensusManager::ConsensusManager(ChainParameters chain_parameters,
                                   StorageDatabase& storage_database,
                                   ProtocolOutgoingRouter& protocol_outgoing_router,
                                   const crypto::PrivateKeys& our_private_keys,
                                   Interface& interface, const EpochManager& epoch_manager,
                                   const LedgerBlock& starting_ledger_block)
: chain_parameters{chain_parameters}
, storage_database{storage_database}
, protocol_outgoing_router{protocol_outgoing_router}
, our_private_keys{our_private_keys}
, interface{interface}
, starting_ledger_block{starting_ledger_block}
, last_committed_block{starting_ledger_block.consensus_block}
, epoch_manager{epoch_manager}
, request_validator_executor{"con_r_v",
                             chain_parameters.local_parameters.num_consensus_validation_workers} {
  // Create the PBFT interface.
  pbft_interface = std::make_unique<ConsensusManagerPbftInterface>(*this);

  // Create the data chain manager.
  consensus_data_chain_manager =
      std::make_unique<ConsensusDataChainManager>(chain_parameters, epoch_manager);

  // We must start with a block that finished the previous epoch or is the genesis block.
  RELEASE_ASSERT(chain_parameters.protocol_parameters.CanStartFromBlock(
      starting_ledger_block.consensus_block.block_number));

  // The PBFT nodes rely on the PBFT storage database keys staying present for every PBFT network
  // which is still ran and responded to.
  RELEASE_ASSERT(chain_parameters.protocol_parameters.storage_database_protocol_parameters
                     .protocol_temporary_min_age_in_epochs >
                 chain_parameters.local_parameters.num_epochs_to_run_pbft_networks);

  // Set the current epoch to epoch of the block after our starting block, as we start from either
  // the genesis block or a block at the end of an epoch. This epoch will be started by the next
  // call to TryStartEpoch.
  current_epoch_number = chain_parameters.protocol_parameters.GetBlockEpochNumber(
      starting_ledger_block.consensus_block.block_number + 1);

  // Make sure we have the right data to start.
  RELEASE_ASSERT(EnsureDataIsLoadedToStartConsensus(chain_parameters, storage_database,
                                                    starting_ledger_block));
}

ConsensusManager::~ConsensusManager() = default;

bool ConsensusManager::EnsureDataIsLoadedToStartConsensus(
    const ChainParameters& chain_parameters, StorageDatabase& storage_database,
    const LedgerBlock& starting_ledger_block) {
  // We must locally have the last `ledger_block_commit_delay` blocks from the previous epoch, so
  // that we have the LedgerBlock's to commit to in the first `ledger_block_commit_delay` blocks of
  // this new epoch.
  //
  // Ensure we have these blocks in the storage database, requesting them if they are missing.
  LedgerBlock current_ledger_block = starting_ledger_block;
  while (true) {
    // Make sure we locally have the LEDGER_BLOCK_HASH_BY_NUMBER entry for this block.
    StorageKey block_number_key =
        StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                               current_ledger_block.consensus_block.block_number);
    if (!storage_database.HasData(block_number_key)) {
      storage_database.SetSmashData(block_number_key, current_ledger_block.ledger_block_hash);
    }

    if (current_ledger_block.consensus_block.block_number == 0) {
      // We have reached the genesis block.
      break;
    }

    // Then see if we have traversed enough blocks.
    if (current_ledger_block.consensus_block.block_number +
            chain_parameters.protocol_parameters.ledger_block_commit_delay <
        starting_ledger_block.consensus_block.block_number) {
      break;
    }

    // Get or request the parent block.
    LedgerBlock parent_block;
    if (!storage_database.GetOrRequestSmashProtocolData(
            StorageKey::KeyFromHash(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH,
                                    current_ledger_block.parent_ledger_block_hash),
            parent_block)) {
      // We do not have this block yet.
      return false;
    }

    // Then set this to the current block.
    current_ledger_block = parent_block;
  }

  // We have all of the data we need.
  return true;
}

void ConsensusManager::Tick() {
  // Tick each of the PBFT networks.
  {
    TIMED_BLOCK(consensus_pbft)
    for (auto& [_, epoch] : epochs) {
      if (epoch->pbft_node) {
        // Tick the PBFT node.
        epoch->pbft_node->Tick(RealClock::now());
      }
    }
  }

  // Try and start the current epoch.
  {
    TIMED_BLOCK(start_or_finish_epoch)
    TryStartEpoch();
  }

  // Broadcast a heartbeat message.
  if (RealClock::now() > next_heartbeat_time) {
    // Broadcast a heartbeat to all peers notifying them what epoch we are on, and give them the
    // chance to tell us to use a PBFT finalised receipt to complete our epoch.
    ConsensusManagerHeartbeatMessage message;
    message.sender = our_private_keys.GetAddress();
    message.epoch_number = current_epoch_number;
    protocol_outgoing_router.BroadcastMessageToAllPeers<ConsensusManagerMessage>(message);
    next_heartbeat_time =
        RealClock::now() + chain_parameters.local_parameters.consensus_manager_heartbeat_interval;

    // Also see if we have downloaded a PBFT finalisation receipt from a storage archive.
    Optional<Hash> archive_finalisation_receipt =
        storage_database.GetSmashData<Hash>(StorageKey::KeyFromInt(
            StorageKeyType::UNTRUSTED_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH,
            current_epoch_number));
    if (archive_finalisation_receipt) {
      // Try and apply the finalisation receipt we have downloaded from an archive. We do this by
      // simulating a `ConsensusFinishedNetworkMessage` message "from the archive".
      ConsensusFinishedNetworkMessage archive_message;
      archive_message.epoch_number = current_epoch_number;
      archive_message.finalised_network_receipt_hash = *archive_finalisation_receipt;
      ReceivedMessage(archive_message);
    }
  }

  // And collect any inactive votes from the peer liveness manager.
  auto inactive_peers = peer_liveness_manager.CollectInactiveVotes();
  if (!inactive_peers.empty()) {
    interface.VotePeersAsInactive(inactive_peers);
  }
}

void ConsensusManager::ReceivedMessage(const ConsensusManagerHeartbeatMessage& message) {
  // Inform the peer liveness manager that a message was received.
  peer_liveness_manager.ReceivedLivenessMessage(message.epoch_number, message.sender);

  if (message.epoch_number >= current_epoch_number) {
    // We have also not finished this epoch, so nothing to send back to this peer.
    return;
  }

  // See if we have the finalised network receipt hash in our storage database.
  Hash finalised_network_receipt_hash;
  if (!storage_database.GetSmashData(
          StorageKey::KeyFromInt(
              StorageKeyType::PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH,
              message.epoch_number),
          finalised_network_receipt_hash)) {
    // We do not have the receipt for this epoch.
    return;
  }

  // Send a message to this peer with this receipt hash.
  spdlog::debug("Sending ConsensusFinishedNetworkMessage to {} for {}", message.sender,
                message.epoch_number);
  protocol_outgoing_router.SendMessageToPeer<ConsensusManagerMessage>(
      message.sender,
      ConsensusFinishedNetworkMessage{message.epoch_number, finalised_network_receipt_hash});
}

void ConsensusManager::ReceivedMessage(const ConsensusFinishedNetworkMessage& message) {
  // This node has responded to one of our heartbeat messages with a message that says they have
  // finished our current epoch, and the hash of the pbft::FinalisedNetworkReceipt which we can
  // locally use to finish the epoch ourselves.
  if (message.epoch_number != current_epoch_number) {
    // We are not currently running this epoch.
    return;
  }

  Epoch& epoch = GetOrCreateEpoch(message.epoch_number);
  if (!epoch.pbft_node) {
    // We have not started the epoch yet.
    return;
  }

  if (epoch.pbft_node->HasAppliedFinalisedNetworkReceipt()) {
    // We have already applied the finalised network receipt for this network.
    return;
  }

  // Get or request the FinalisedNetworkReceipt.
  pbft::FinalisedNetworkReceipt finalised_network_receipt;
  if (!storage_database.GetOrRequestSmashProtocolData(
          StorageKey::KeyFromHash(StorageKeyType::PBFT_FINALISED_NETWORK_RECEIPT,
                                  message.finalised_network_receipt_hash),
          finalised_network_receipt)) {
    // We have not downloaded the receipt yet. We will retry this the next time we receive a
    // `ConsensusFinishedNetworkMessage`.
    return;
  }

  // Apply this to the PBFT node.
  epoch.pbft_node->ApplyFinalisedNetworkReceipt(finalised_network_receipt);

  // And try and move to the next epoch.
  TryStartEpoch();
}

void ConsensusManager::ReceivedMessage(const ConsensusPbftMessage& serialised_message) {
  // Deserialise the message.
  static thread_local pbft::PbftMessage message;
  if (!smash::DeserialiseFromBuffer(serialised_message.serialised_pbft_message, message)) {
    // This is an invalid message.
    return;
  }

  // Get the epoch that this message is for.
  EpochNumber epoch_number = pbft::GetPbftMessageNetworkDescriptor(message).pbft_network_id;
  if (epoch_number + chain_parameters.local_parameters.num_epochs_to_run_pbft_networks <
      current_epoch_number) {
    // This is for an epoch that we are no longer responding to. Drop the message.
    return;
  }

  Epoch& message_epoch = GetOrCreateEpoch(epoch_number);
  if (message_epoch.pbft_node) {
    // We already have the PBFT node for this epoch. Forward the message.
    RELEASE_ASSERT(message_epoch.pending_pbft_messages.empty());
    message_epoch.pbft_node->ReceivedMessage(std::move(message));
  } else if (epoch_number >= current_epoch_number) {
    // We have not created the PBFT node for this epoch yet. Buffer the message.
    if (message_epoch.pending_pbft_messages.size() >=
        chain_parameters.local_parameters.max_pbft_messages_to_buffer) {
      // We have too many messages in the buffer. Drop the message.
      return;
    }

    message_epoch.pending_pbft_messages.insert(message_epoch.pending_pbft_messages.end(),
                                               serialised_message.serialised_pbft_message.begin(),
                                               serialised_message.serialised_pbft_message.end());
  } else {
    // This is for an old epoch where we do not locally have a PBFT node to respond with. Drop the
    // message.
  }
}

void ConsensusManager::SubmitTransaction(const AdvanceDataChainTransaction& transaction) {
  // Find the epoch which this transaction should go in.
  Epoch& epoch =
      GetOrCreateEpoch(transaction.head_commitment.data_chain_id.data_chain_epoch_number);
  if (!epoch.pbft_node) {
    // This epoch has not started yet. Buffer up the transaction.
    epoch.pending_submitted_transactions.emplace_back(transaction);
    return;
  }

  // And serialise the transaction into a PBFT request.
  std::vector<std::uint8_t> serialised_transaction = smash::SerialiseToVector(transaction);

  // Then submit to the epoch's PBFT node.
  epoch.pbft_node->SendRequest(std::move(serialised_transaction));
}

void ConsensusManager::TryStartEpoch() {
  if (GetOrCreateEpoch(current_epoch_number).pbft_node) {
    // We have already started the current epoch.
    return;
  }

  if (!epoch_manager.HasEpoch(current_epoch_number)) {
    // We do not locally have the information for the current epoch.
    return;
  }

  // We must be starting from the correct block for this new epoch.
  RELEASE_ASSERT(chain_parameters.protocol_parameters.GetBlockEpochNumber(
                     last_committed_block.block_number + 1) == current_epoch_number);

  spdlog::info("ConsensusManager starting epoch {}", current_epoch_number);

  // Find the timestamp of the most recent block. This is the start time of the next epoch.
  UnixTimestampMillis epoch_start_time = last_committed_block.timestamp;

  // Create the PBFT network for this new epoch.
  Epoch& new_epoch = GetOrCreateEpoch(current_epoch_number);
  new_epoch.pbft_node = CreatePBFTNode(current_epoch_number, epoch_start_time);
  kCurrentEpochNumber.Set(current_epoch_number);
  kCurrentEpochSize.Set(epoch_manager.GetEpoch(current_epoch_number).GetCommitteeSize());
  kIsInCurrentEpoch.Set(
      epoch_manager.GetEpoch(current_epoch_number).IsInCommittee(our_private_keys.GetAddress())
          ? 1
          : 0);

  // And notify the components of the new epoch.
  consensus_data_chain_manager->EpochStarted(new_epoch.epoch_number);
  peer_liveness_manager.EpochStarted(epoch_manager.GetEpoch(new_epoch.epoch_number));

  // And notify the interface of the new epoch.
  interface.EpochStarted(new_epoch.epoch_number);

  // Clean up old epochs, as we no longer need to support PBFT late joiners to it. This will stop us
  // responding to any PBFT messages for these epochs.
  if (current_epoch_number > chain_parameters.local_parameters.num_epochs_to_run_pbft_networks) {
    while (!epochs.empty() &&
           epochs.begin()->first < current_epoch_number -
                   chain_parameters.local_parameters.num_epochs_to_run_pbft_networks) {
      epochs.erase(epochs.begin());
    }
  }

  // And drain all of the pending messages for the new epoch.
  {
    smash::SmashDecoder decoder{new_epoch.pending_pbft_messages};
    pbft::PbftMessage message;
    while (decoder.TryRead(message)) {
      new_epoch.pbft_node->ReceivedMessage(std::move(message));
    }
  }
  new_epoch.pending_pbft_messages.clear();
  new_epoch.pending_pbft_messages.shrink_to_fit();

  // Then flush the pending submitted transactions for this epoch.
  for (const AdvanceDataChainTransaction& transaction : new_epoch.pending_submitted_transactions) {
    SubmitTransaction(transaction);
  }
  new_epoch.pending_submitted_transactions.clear();
  new_epoch.pending_submitted_transactions.shrink_to_fit();
}

bool ConsensusManagerPbftInterface::ValidateRequests(
    pbft::PbftNetworkDescriptor network_descriptor,
    Span<const pbft::RequestPayload> requests) const {
  // Validate the requests in parallel.
  std::atomic_bool any_request_failed = false;
  manager.request_validator_executor.ParallelForEachIndex(
      0, requests.size(), [&](std::size_t from, std::size_t to) {
        for (std::size_t i = from; i < to; i++) {
          const auto& request = requests[i];

          // Deserialise the consensus transaction from the PBFT request.
          static thread_local AdvanceDataChainTransaction consensus_transaction;
          if (!smash::DeserialiseFromBuffer(request.data, consensus_transaction)) {
            // This was an invalid transaction.
            spdlog::warn("Invalid transaction {}", BytesToHex(request.data));
            any_request_failed = true;
            return;
          }

          // Get the epoch data for this PBFT network.
          const EpochData& epoch_data =
              manager.epoch_manager.GetEpoch(network_descriptor.pbft_network_id);

          // And validate the request.
          if (!consensus_transaction.Verify(epoch_data)) {
            any_request_failed = true;
          }
        }
      });
  return !any_request_failed;
}

void ConsensusManagerPbftInterface::RequestBatchCommitted(const pbft::RequestBatch& request_batch) {
  RELEASE_ASSERT(manager.current_epoch_number == request_batch.network_descriptor.pbft_network_id);

  if (request_batch.network_descriptor.pbft_network_id == 0 && request_batch.sequence_number == 0) {
    // This is committing the first block on the entire chain. This is a special case, where we
    // already have a genesis block that this request batch is trying to commit. In this case, we
    // simply drop this request batch, using the genesis block instead.
    RELEASE_ASSERT(manager.last_committed_block.block_number == 0);
    return;
  }

  // This must be the request batch we expect.
  RELEASE_ASSERT(manager.chain_parameters.protocol_parameters.GetBlockIndexInEpoch(
                     manager.last_committed_block.block_number + 1) ==
                 request_batch.sequence_number);

  // Execute each of the included advancements.
  for (const pbft::RequestPayload& request : request_batch.request_payloads) {
    // Deserialise the advance transaction from the PBFT request.
    static thread_local AdvanceDataChainTransaction advance_transaction;
    if (!smash::DeserialiseFromBuffer(request.data, advance_transaction)) {
      // This was an invalid transaction. This should not be possible as all of these requests have
      // been validated above.
      spdlog::fatal(
          "Invalid serialisation of an advance transaction was committed on request batch {}: {}",
          request_batch, request.data);
      continue;
    }

    // Apply the transaction to the data chain manager.
    manager.consensus_data_chain_manager->ExecuteTransaction(advance_transaction);
  }

  // Then create the new ConsensusBlock for this request batch.
  ConsensusBlock consensus_block;
  consensus_block.block_number = manager.last_committed_block.block_number + 1;
  consensus_block.proposer_address = request_batch.proposer_address;
  // Ensure the timestamp remains monotonic.
  consensus_block.timestamp =
      std::max(request_batch.timestamp, manager.last_committed_block.timestamp);
  consensus_block.parent_consensus_block_hash = manager.last_committed_block.consensus_block_hash;

  // The sequence commitment holds the ledger block hash from `ledger_block_commit_delay` blocks
  // ago, or a zero hash if this block number is under `ledger_block_commit_delay`.
  //
  // Add this to the consensus block.
  if (consensus_block.block_number <
      manager.chain_parameters.protocol_parameters.ledger_block_commit_delay) {
    RELEASE_ASSERT(request_batch.sequence_commitment == ZeroHash());
    consensus_block.delayed_ledger_block_number = 0;
    consensus_block.delayed_ledger_block_hash = ZeroHash();
  } else {
    consensus_block.delayed_ledger_block_number = consensus_block.block_number -
        manager.chain_parameters.protocol_parameters.ledger_block_commit_delay;
    consensus_block.delayed_ledger_block_hash = request_batch.sequence_commitment;
  }

  // Fill the data chain blocks for this consensus block.
  manager.consensus_data_chain_manager->FillDataChainBlocksInNextBlock(consensus_block);

  // Fill the consensus block hash.
  consensus_block.consensus_block_hash = consensus_block.CalculateHash();

  // Then notify the interface.
  manager.interface.ConsensusBlockCommitted(consensus_block);

  // And update the last committed block.
  manager.last_committed_block = std::move(consensus_block);
}

void ConsensusManagerPbftInterface::NetworkFinished(
    const pbft::FinalisedNetworkReceipt& finalised_network_receipt) {
  RELEASE_ASSERT(
      manager.current_epoch_number ==
      finalised_network_receipt.final_checkpoint_certificate.network_descriptor.pbft_network_id);

  // Serialise the receipt.
  ByteSpanConst serialised_receipt = smash::SerialiseToBuffer(finalised_network_receipt);
  Hash receipt_hash = BLAKE3::HashData(serialised_receipt);
  spdlog::info("ConsensusManager saving finalised network receipt {} for epoch {}", receipt_hash,
               manager.current_epoch_number);

  // Save the finalised network receipt to the storage database. We key the receipt by its BLAKE3
  // hash so that it can be requested and verified across the network.
  manager.storage_database.SetData(
      StorageKey::KeyFromHash(StorageKeyType::PBFT_FINALISED_NETWORK_RECEIPT, receipt_hash),
      serialised_receipt);

  // And save a mapping from epoch number to this receipt hash.
  manager.storage_database.SetSmashData(
      StorageKey::KeyFromInt(StorageKeyType::PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH,
                             manager.current_epoch_number),
      receipt_hash);

  // Notify the interface that this epoch has finished.
  manager.interface.EpochFinished(manager.current_epoch_number);

  // And then move to the next epoch. The PBFT node will be created for this epoch in the next call
  // to TryStartEpoch.
  const EpochNumber next_epoch_number = manager.current_epoch_number + 1;
  spdlog::info("Epoch {} has finished in the consensus manager. Starting next epoch: {}",
               manager.current_epoch_number, next_epoch_number);
  manager.current_epoch_number = next_epoch_number;
}

pbft::PbftExecutionStatus
ConsensusManagerPbftInterface::GetRequestExecutionStatus(const pbft::RequestPayload& request) {
  // Deserialise the consensus transaction from the PBFT request.
  static thread_local AdvanceDataChainTransaction consensus_transaction;
  if (!smash::DeserialiseFromBuffer(request.data, consensus_transaction)) {
    // This was an invalid transaction, so can never be executed.
    return pbft::PbftExecutionStatus::CAN_NEVER_BE_EXECUTED;
  }

  return manager.consensus_data_chain_manager->GetTransactionExecutionStatus(consensus_transaction);
}

void ConsensusManagerPbftInterface::AddRequestToProposalPool(const pbft::RequestPayload& request) {
  // Deserialise the consensus transaction from the PBFT request.
  static thread_local AdvanceDataChainTransaction consensus_transaction;
  if (!smash::DeserialiseFromBuffer(request.data, consensus_transaction)) {
    // This was an invalid transaction.
    spdlog::debug("Received invalid advance data chain transaction to mempool. Dropping. {}",
                  request.data);
    return;
  }

  return manager.consensus_data_chain_manager->AddTransactionToMempool(consensus_transaction);
}

std::vector<pbft::RequestPayload>
ConsensusManagerPbftInterface::GetRequestsToProposeFromProposalPool(
    pbft::PbftNetworkDescriptor network_descriptor, SequenceNumber sequence_number) {
  TIMED_BLOCK(consensus_manager_get_requests_from_pool)

  if (network_descriptor.pbft_network_id == 0 && sequence_number == 0) {
    // We don't propose anything into the genesis block, as it gets skipped during committment
    // anyway.
    return {};
  }

  std::vector<pbft::RequestPayload> requests_to_propose;

  auto propose_transaction = [&](const AdvanceDataChainTransaction& transaction) {
    pbft::RequestPayload request;
    request.data = smash::SerialiseToVector(transaction);
    request.payload_hash = BLAKE3::HashData(request.data);
    requests_to_propose.emplace_back(std::move(request));
  };

  manager.consensus_data_chain_manager->ProposeTransactionsFromMempool(propose_transaction);
  return requests_to_propose;
}

Optional<Hash> ConsensusManagerPbftInterface::GetSequenceCommitment(
    const pbft::PbftNetworkDescriptor network_descriptor, const SequenceNumber sequence_number) {
  // Try to get the old ledger block hash required by the specified consensus block.

  // First we need to get the block number that the PBFT node is referring to. The network ID of the
  // PBFT node represents the Epoch it is in, and the sequence number is the block index in that
  // Epoch.
  LedgerBlockNumber commitment_block_number =
      manager.chain_parameters.protocol_parameters.GetBlockNumberFromIndexInEpoch(
          network_descriptor.pbft_network_id, sequence_number);

  // At each block number we commit to the results of executing the block
  // `ledger_block_commit_delay` blocks ago. We do this by committing to its LedgerBlock hash.

  // In the case where we are less than `ledger_block_commit_delay`, we just return the zero hash
  // (as there is no block before then).
  if (commitment_block_number <
      manager.chain_parameters.protocol_parameters.ledger_block_commit_delay) {
    return ZeroHash();
  }

  // Then work out the block number that is `ledger_block_commit_delay` blocks ago.
  LedgerBlockNumber block_number_for_commitment = commitment_block_number -
      manager.chain_parameters.protocol_parameters.ledger_block_commit_delay;

  // Then check if we have executed this block number.
  Optional<LedgerBlockNumber> latest_ledger_block =
      manager.storage_database.GetSmashData<LedgerBlockNumber>(
          StorageKey::SingletonKey(StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER));
  if (!latest_ledger_block || *latest_ledger_block < block_number_for_commitment) {
    // We have not executed this block number yet, so cannot commit to this block.
    return std::nullopt;
  }

  // And finally get the hash of this block.
  Hash ledger_block_hash;
  if (!manager.storage_database.GetSmashData(
          StorageKey::KeyFromInt(StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER,
                                 block_number_for_commitment),
          ledger_block_hash)) {
    // This ledger block isn't in the storage DB yet, so we haven't committed to anything for this
    // sequence number.
    return std::nullopt;
  }

  return ledger_block_hash;
}

void ConsensusManagerPbftInterface::SendMessageToPeer(const Address& peer,
                                                      const pbft::PbftMessage& message) {
  // Serialise the message.
  ByteSpanConst serialised_message = smash::SerialiseToBuffer(message);
  static thread_local ConsensusManagerMessage consensus_message = ConsensusPbftMessage{};
  std::get<ConsensusPbftMessage>(consensus_message)
      .serialised_pbft_message.assign(serialised_message.begin(), serialised_message.end());

  // And send to the protocol router.
  manager.protocol_outgoing_router.SendMessageToPeer(peer, consensus_message);
}

void ConsensusManagerPbftInterface::SendMessageToAllPeers(const pbft::PbftMessage& message) {
  // Serialise the message.
  ByteSpanConst serialised_message = smash::SerialiseToBuffer(message);
  static thread_local ConsensusManagerMessage consensus_message = ConsensusPbftMessage{};
  std::get<ConsensusPbftMessage>(consensus_message)
      .serialised_pbft_message.assign(serialised_message.begin(), serialised_message.end());

  // Then broadcast the message to all peers.
  manager.protocol_outgoing_router.BroadcastMessageToAllPeers(consensus_message, true);
}

void ConsensusManagerPbftInterface::FlushMessages() {
  manager.protocol_outgoing_router.FlushMessages();
}

ConsensusManager::Epoch& ConsensusManager::GetOrCreateEpoch(EpochNumber epoch_number) {
  if (!epochs.count(epoch_number)) {
    epochs.emplace(epoch_number, std::make_unique<Epoch>(Epoch{epoch_number}));
  }
  return *epochs.at(epoch_number);
}

std::unique_ptr<pbft::PbftNode>
ConsensusManager::CreatePBFTNode(EpochNumber epoch_number, UnixTimestampMillis epoch_start_time) {
  // Lookup the epoch data.
  const EpochData& epoch_data = epoch_manager.GetEpoch(epoch_number);

  // Create the PBFT node.
  pbft::PbftNetworkSetup network_setup;
  // We use the epoch number as the PBFT network ID.
  network_setup.network_descriptor.pbft_network_id = epoch_number;
  // For the specification ID, we use the network ID, to ensure that we are only talking to nodes on
  // the same network.
  network_setup.network_descriptor.specification_id =
      HashFromInt(chain_parameters.protocol_parameters.network_id);
  network_setup.network_start_time = UnixMillisToTimePoint(epoch_start_time);
  network_setup.total_num_request_batches =
      chain_parameters.protocol_parameters.ledger_blocks_per_epoch;

  pbft::PbftParameters pbft_parameters;
  pbft_parameters.protocol_parameters =
      chain_parameters.protocol_parameters.pbft_protocol_parameters;
  pbft_parameters.local_parameters = chain_parameters.local_parameters.pbft_local_parameters;

  // We lock the PBFT network if we have ever locally finished this epoch, so that this node will
  // never re-sign a conflicting request batch or view change (even when its PBFT_PERSISTENT_STATE
  // has been deleted or pruned).
  pbft_parameters.local_parameters.disable_signing =
      storage_database.HasData(StorageKey::KeyFromInt(
          StorageKeyType::PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH, epoch_number));
  // Make sure `PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH` keys are never being pruned.
  static_assert(GetStorageClassOfKeyType(
                    StorageKeyType::PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH) ==
                StorageClass::PROTOCOL_PERMANENT);

  return std::make_unique<pbft::PbftNode>(pbft_parameters, network_setup, storage_database,
                                          our_private_keys, epoch_data, *pbft_interface,
                                          RealClock::now());
}

}  // namespace somnia