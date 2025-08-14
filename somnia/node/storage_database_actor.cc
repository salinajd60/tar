#include "somnia/node/storage_database_actor.h"

#include "node_actor_manager.h"

namespace somnia {

struct SnapshotBlobProtocolValidator : StorageDatabaseValidator {
  virtual bool ValidateValue(const StorageKey& key, StorageValueView value) override {
    // Snapshot blobs are keyed by their BLAKE3 hash.
    return key.key_data == StorageKeyData(BLAKE3::HashData(value));
  }
};

struct DataChainBlockProtocolValidator : StorageDatabaseValidator {
  virtual bool ValidateValue(const StorageKey& key, StorageValueView value) override {
    // Data chain blocks are smash serialised. Try and deserialise the block.
    DataChain::BlockView block;
    if (!smash::DeserialiseFromBuffer(value, block)) {
      // This is an invalid value.
      return false;
    }

    if (key.key_data.GetDataAsHash() != block.block_hash) {
      // This is the wrong block.
      return false;
    }

    // Then validate the block itself.
    return block.Validate();
  }
};

struct LedgerBlockProtocolValidator : StorageDatabaseValidator {
  LedgerBlockProtocolValidator(const ChainParameters& chain_parameters)
  : chain_parameters{chain_parameters} {}

  virtual bool ValidateValue(const StorageKey& key, StorageValueView value) override {
    // Ledger blocks are smash serialised as LedgerBlocks. Try and deserialise the block.
    static thread_local LedgerBlock ledger_block;
    if (!smash::DeserialiseFromBuffer(value, ledger_block)) {
      // This is an invalid value.
      return false;
    }

    if (key.key_data.GetDataAsHash() != ledger_block.ledger_block_hash) {
      // This is the wrong block.
      return false;
    }

    // Then verify the hash of the block.
    return ledger_block.CalculateHash(chain_parameters) == ledger_block.ledger_block_hash;
  }

private:
  const ChainParameters chain_parameters;
};

struct PbftFinalisedNetworkReceiptProtocolValidator : StorageDatabaseValidator {
  virtual bool ValidateValue(const StorageKey& key, StorageValueView value) override {
    // PBFT_FINALISED_NETWORK_RECEIPT keys are keyed by their BLAKE3 hash.
    return key.key_data == StorageKeyData(BLAKE3::HashData(value));
  }
};

StorageDatabaseActor::StorageDatabaseActor(NodeActorManager& node_actor_manager,
                                           const ChainParameters& chain_parameters,
                                           const Address& our_address,
                                           StorageDatabase& in_storage_database)
: Actor(
      "storage_db",
      chain_parameters.local_parameters.actor_queue_parameters.max_in_storage_database_input_queue)
, storage_database{in_storage_database} {
  SetTickInterval(std::chrono::milliseconds(1));

  // Setup the storage database for protocol sharing.
  storage_database.SetupProtocolSharing(
      our_address, node_actor_manager.protocol_network.GetAsyncProtocolNetwork(), *this);

  // Set the storage validators.
  storage_database.AddValidator(
      StorageKeyType::SNAPSHOT_BLOB,
      *protocol_validators.emplace_back(std::make_unique<SnapshotBlobProtocolValidator>()));
  storage_database.AddValidator(
      StorageKeyType::GENESIS_SNAPSHOT_BLOB,
      *protocol_validators.emplace_back(std::make_unique<SnapshotBlobProtocolValidator>()));
  storage_database.AddValidator(
      StorageKeyType::DATA_CHAIN_BLOCK,
      *protocol_validators.emplace_back(std::make_unique<DataChainBlockProtocolValidator>()));
  storage_database.AddValidator(
      StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH,
      *protocol_validators.emplace_back(
          std::make_unique<LedgerBlockProtocolValidator>(chain_parameters)));
  storage_database.AddValidator(
      StorageKeyType::PBFT_FINALISED_NETWORK_RECEIPT,
      *protocol_validators.emplace_back(
          std::make_unique<PbftFinalisedNetworkReceiptProtocolValidator>()));
  storage_database.AddValidator(
      StorageKeyType::UNTRUSTED_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH,
      *protocol_validators.emplace_back(std::make_unique<UntrustedStorageDatabaseValidator>()));

  // And allow protocol sharing for these key types.
  storage_database.AllowProtocolSharing(StorageKeyType::SNAPSHOT_BLOB);
  storage_database.AllowProtocolSharing(StorageKeyType::GENESIS_SNAPSHOT_BLOB);
  storage_database.AllowProtocolSharing(StorageKeyType::DATA_CHAIN_BLOCK);
  storage_database.AllowProtocolSharing(StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH);
  storage_database.AllowProtocolSharing(StorageKeyType::PBFT_FINALISED_NETWORK_RECEIPT);
}

void StorageDatabaseActor::Tick() {
  // Tick the storage database.
  storage_database.Tick();
}

void StorageDatabaseActor::ProcessInput(StorageDatabaseActorInput&& input) {
  Match(std::move(input), [&](StorageDatabaseEpochFinishedMessage&& message) {
    // Notify the storage manager that this epoch has finished.
    storage_database.EpochFinished(message.epoch_number, message.final_ledger_block_hash);
  });
}

void StorageDatabaseActor::SendMessageToPeer(ProtocolOutgoingRouter& protocol_outgoing_router,
                                             const Address& peer,
                                             const StorageDatabaseProtocolSharingMessage& message) {
  protocol_outgoing_router.SendMessageToPeer(peer, message);
}

void StorageDatabaseActor::SendMessageToPeers(
    ProtocolOutgoingRouter& protocol_outgoing_router, const std::vector<Address>& peers,
    const StorageDatabaseProtocolSharingMessage& message) {
  protocol_outgoing_router.BroadcastMessageToPeers(peers, message);
}

void StorageDatabaseActor::BroadcastMessageToAllPeers(
    ProtocolOutgoingRouter& protocol_outgoing_router,
    const StorageDatabaseProtocolSharingMessage& message) {
  protocol_outgoing_router.BroadcastMessageToAllPeers(message);
}

}  // namespace somnia