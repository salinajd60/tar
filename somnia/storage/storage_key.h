#pragma once

#include "somnia/lib/blake.h"
#include "somnia/lib/common.h"
#include "somnia/protocol/resource_system.h"
#include "somnia/protocol/resource_system_parameters.h"
#include "storage_parameters.h"

namespace somnia {

// The enum values must stay stable across the lifetime of the database. To add a new key type, just
// add a new enum value without changing the value of anything else, and then increment
// `kNumValues`.
//
// You then need to choose what StorageClass your key falls under, and update
// `GetStorageClassOfKeyType`. See StorageDatabase documentation for details.
enum class StorageKeyType {
  // These are keyed by their BLAKE3 hash.
  SNAPSHOT_BLOB = 0,

  // These are keyed by their data chain block hash.
  DATA_CHAIN_BLOCK = 1,

  // This is a singleton key which holds the most recently finished ledger block number.
  LATEST_LEDGER_BLOCK_NUMBER = 2,

  // These are `LedgerBlock`s keyed by their ledger block hash. These are shared over the protocol
  // resource system and do not include historical results.
  PROTOCOL_LEDGER_BLOCK_BY_HASH = 3,

  // These are keyed by block number, and point to the ledger block hash at that number.
  LEDGER_BLOCK_HASH_BY_NUMBER = 4,

  // This is a singleton key stored forever.
  GENESIS_BLOCK_HASH = 6,

  // This is a singleton key which holds the most recent ledger block number and hash which this
  // node can safely start from (i.e. has successfully reached consensus). This is a smash encoded
  // std::pair<LedgerBlockNumber, Hash>.
  LATEST_STARTABLE_LEDGER_BLOCK = 7,

  // This contains internal data about an epoch when it finishes.
  INTERNAL_EPOCH_DATA = 8,

  // These are keyed by their PbftPersistentState hash.
  PBFT_PERSISTENT_STATE = 11,

  // All data chains that this node starts to publish on have their epoch added using this key, to
  // prevent the node starting the same data chain if the node is restarted.
  STARTED_DATA_CHAIN_EPOCH = 12,

  // This node stores all peer's data chains which it has started signing responses for. A node will
  // not restart signing head commitments once it restarts (in case it starts to load a different
  // fork)
  STARTED_PEER_DATA_CHAINS = 14,

  // When a PBFT network finishes, we store the pbft::FinalisedNetworkReceipt, which lets other
  // nodes complete this PBFT network by requesting this key. The key is the BLAKE3 hash of the
  // serialised network receipt.
  PBFT_FINALISED_NETWORK_RECEIPT = 15,

  // This is keyed by epoch number and the value is the key into PBFT_FINALISED_NETWORK_RECEIPT.
  // TODO rename this to LOCAL_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH after the names
  // are independent of folders.
  PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH = 16,

  // This is a singleton key that holds the last known peers of the node so the node can reconnect
  // to them upon a restart.
  KNOWN_PEERS = 17,

  // When a node downloads a storage archive containing the PBFT information, these need to indicate
  // for which epoch the PBFT finalised network receipt is for. The node does not need to trust
  // this, as the finalised network receipt will fail to apply if it is wrong. This key contains
  // this mapping for receipts that have been downloaded via an archive.
  UNTRUSTED_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH = 18,

  // This key stores a bloom filter that the
  // HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK might be
  // pointing to.  This is keyed by the starting block number of the bloom filter's block range.
  HISTORICAL_BLOOM_FILTER = 19,

  // This key stores a mapping from a block number to the bloom filter that block is a part of.
  HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK = 20,

  // These are `HistoricalLedgerBlock`s keyed by their ledger block hash.
  HISTORICAL_BLOCKS = 21,

  // These are `HistoricalTransactionBundlePointer`s keyed by their transaction bundle IDs.
  HISTORICAL_TRANSACTION_BUNDLE_POINTERS = 22,

  // This is an optional index used by Ice to map ice keys to known slot indices. Note that this is
  // a "multi-map" where only a superset is required, so key collisions across Ice databases are
  // still acceptable (i.e. no need to namespace by Ice database name).
  ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX = 23,

  // This is a mapping of Ice cache slot index hash to a true boolean, indicating which snapshots
  // have been indexed.
  ICE_CACHE_INDEX_INDEXED_SNAPSHOTS = 24,

  // These are keyed by their BLAKE3 hash. We keep the genesis snapshot blobs separate as we never
  // prune them (due to them being required for replay).
  GENESIS_SNAPSHOT_BLOB = 25,

  // This is used by Cuthbert to store temporary world state. This is automatically cleared every
  // time the storage database is opened, as it is only used local to a node instance.
  CUTHBERT_WORLD_STATE = 26,

  kNumValues = CUTHBERT_WORLD_STATE + 1
};

void ForEachStorageKeyType(FunctionView<void(StorageKeyType)> func);

// Each StorageKeyType has an associated storage class. These are explained in the StorageDatabase
// documentation.
enum class StorageClass {
  // Data added in the PROTOCOL_TEMPORARY class are required to be stored by the protocol itself,
  // for at least a minimum protocol defined time (in epochs).
  PROTOCOL_TEMPORARY = 0,

  // Data in the `PROTOCOL_PERMANENT` class is the same as `PROTOCOL_TEMPORARY`, except it can
  // never be discarded.
  PROTOCOL_PERMANENT = 1,

  // Data added in the HISTORY class is not required by the protocol, but is data stored in order to
  // serve the API, or for archival purposes. All data with this storage class is recoverable by
  // replaying the chain, and so it does not need to be written to the WAL.
  HISTORY = 2,

  // Data added in the LOCAL_PERMANENT class is data that is local to the node itself. It can be
  // used for data managed by the storage database. This data is not backed up by the protocol.
  LOCAL_PERMANENT = 3,
};

inline constexpr StorageClass GetStorageClassOfKeyType(StorageKeyType key_type) {
  switch (key_type) {
  case StorageKeyType::SNAPSHOT_BLOB:
  case StorageKeyType::PROTOCOL_LEDGER_BLOCK_BY_HASH:
  case StorageKeyType::LEDGER_BLOCK_HASH_BY_NUMBER:
  case StorageKeyType::PBFT_PERSISTENT_STATE:
  case StorageKeyType::STARTED_DATA_CHAIN_EPOCH:
  case StorageKeyType::STARTED_PEER_DATA_CHAINS:
    return StorageClass::PROTOCOL_TEMPORARY;

  case StorageKeyType::DATA_CHAIN_BLOCK:
  case StorageKeyType::PBFT_FINALISED_NETWORK_RECEIPT:
  case StorageKeyType::PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH:
  case StorageKeyType::GENESIS_SNAPSHOT_BLOB:
    return StorageClass::PROTOCOL_PERMANENT;

  case StorageKeyType::HISTORICAL_BLOCKS:
  case StorageKeyType::HISTORICAL_TRANSACTION_BUNDLE_POINTERS:
  case StorageKeyType::HISTORICAL_BLOOM_FILTER:
  case StorageKeyType::HISTORICAL_BLOOM_FILTER_BLOCK_TO_BLOOM_FILTER_STARTING_BLOCK:
    return StorageClass::HISTORY;

  case StorageKeyType::GENESIS_BLOCK_HASH:
  case StorageKeyType::INTERNAL_EPOCH_DATA:
  case StorageKeyType::KNOWN_PEERS:
  case StorageKeyType::LATEST_LEDGER_BLOCK_NUMBER:
  case StorageKeyType::LATEST_STARTABLE_LEDGER_BLOCK:
    // This index requires that values are never pruned, but it is an optional index only used on
    // archive RPC nodes.
  case StorageKeyType::ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX:
  case StorageKeyType::ICE_CACHE_INDEX_INDEXED_SNAPSHOTS:
  case StorageKeyType::UNTRUSTED_PBFT_EPOCH_NUMBER_TO_FINALISED_NETWORK_RECEIPT_HASH:
  case StorageKeyType::CUTHBERT_WORLD_STATE:
    return StorageClass::LOCAL_PERMANENT;

  default:
    RELEASE_ASSERT(false);
    return StorageClass::LOCAL_PERMANENT;
  }
}

inline constexpr bool StorageKeyTypeRequiresReliableWrites(StorageKeyType key_type) {
  if (GetStorageClassOfKeyType(key_type) == StorageClass::HISTORY) {
    // History storage keys are fully recoverable so we don't require reliable writes (meaning we
    // don't write to the write-ahead-log).
    return false;
  }

  if (key_type == StorageKeyType::SNAPSHOT_BLOB) {
    // We also don't require the write-ahead-log for snapshots, as the snapshots can also be fully
    // recovered by replaying the frontend.
    return false;
  }

  if (key_type == StorageKeyType::ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX ||
      key_type == StorageKeyType::ICE_CACHE_INDEX_INDEXED_SNAPSHOTS) {
    // Although these key types can never be pruned, we don't need to write them to the WAL as they
    // will be replayed if the node exits before being flushed to disk (as we flush at the end of
    // every epoch).
    return false;
  }

  return true;
}

inline constexpr bool StorageKeyTypeShouldUseHighThroughputMemtable(StorageKeyType key_type) {
  // These key types have a high write throughput so should use a hashmap based memtable at the cost
  // of higher memory and worse concurrent write speeds.
  switch (key_type) {
  case StorageKeyType::HISTORICAL_TRANSACTION_BUNDLE_POINTERS:
  case StorageKeyType::SNAPSHOT_BLOB:
  case StorageKeyType::ICE_CACHE_INDEX_KEY_TO_SLOT_INDEX:
  case StorageKeyType::CUTHBERT_WORLD_STATE:
    return true;
  default:
    return false;
  }
}

inline constexpr bool StorageKeyTypeRequiresBackups(StorageKeyType key_type) {
  if (GetStorageClassOfKeyType(key_type) == StorageClass::HISTORY) {
    // History storage keys are fully recoverable so we don't need to back them up.
    return false;
  }

  if (key_type == StorageKeyType::SNAPSHOT_BLOB) {
    // We also don't need to backup the snapshot blobs, as the snapshots can also be fully recovered
    // by replaying the frontend. Note that the genesis snapshot blobs _are_ required for a replay
    // of history, and are therefore kept in a separate key type GENESIS_SNAPSHOT_BLOB, which is
    // backed up.
    return false;
  }

  return true;
}

inline constexpr bool StorageKeyTypeClearedOnOpen(StorageKeyType key_type) {
  if (key_type == StorageKeyType::CUTHBERT_WORLD_STATE) {
    // Cuthbert stores its world state in the storage database, but each Cuthbert instance (i.e. on
    // node restart) starts from fresh state, so we should clear the storage database on node
    // restart.
    return true;
  }

  return false;
}

template <typename T>
struct PerStorageKeyTypeArray {
  PerStorageKeyTypeArray() {
    data.resize(static_cast<std::size_t>(StorageKeyType::kNumValues));
  }

  T& operator[](std::size_t index) {
    return data[index];
  }

  const T& operator[](std::size_t index) const {
    return data[index];
  }

  auto CollectProperties() const {
    return smash::Properties(data);
  }

  // This is called by Smash after a successful or unsuccessful decode of this type.
  void PostSmashDeserialise() {
    // Make sure the data size matches the current build's number of storage key types. This keeps
    // this class forwards and backwards compatible.
    data.resize(static_cast<std::size_t>(StorageKeyType::kNumValues));
  }

private:
  std::vector<T> data;
};

struct StorageKeyData {
  StorageKeyData() : data{} {}
  StorageKeyData(const Hash& hash) : data{hash} {}

  template <typename... Args>
  static StorageKeyData HashCombinedKeyData(Args&&... args) {
    return StorageKeyData(smash::HashCombine(std::forward<Args>(args)...));
  }

  auto CollectProperties() const {
    return smash::Properties(data);
  }

  bool operator==(const StorageKeyData& other) const {
    return data == other.data;
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "{}", data);
  }

  Hash GetDataAsHash() const {
    return data;
  }

private:
  MAYBE_UNUSED std::array<std::uint8_t, 32> data;
};

using StorageValue = std::string;
using StorageValueView = std::string_view;

PACKED_STRUCT_START
struct StorageKey {
  StorageKeyType key_type;
  StorageKeyData key_data;

private:
  // If this is set to true, this key in the storage database represents a "marker" whose value is
  // the sequence number the last time this key was touched in the storage database, via
  // TouchProtocolTemporaryKey.
  bool is_touched_marker = false;

public:
  StorageKey() : key_type{0}, key_data{} {}

  static StorageKey KeyFromHash(StorageKeyType key_type, Hash key_data) {
    return StorageKey(key_type, key_data);
  }

  static StorageKey KeyFromInt(StorageKeyType key_type, uint256 integer) {
    return StorageKey(key_type, HashFromInt(integer));
  }

  static StorageKey SingletonKey(StorageKeyType key_type) {
    return StorageKey(key_type, ZeroHash());
  }

  template <typename... Args>
  static StorageKey HashCombinedKey(StorageKeyType key_type, Args&&... args) {
    return StorageKey(key_type, StorageKeyData::HashCombinedKeyData(std::forward<Args>(args)...));
  }

  std::string_view KeyStringView() const {
    // The key is just bytewise interpreted.
    static_assert(traits::IsDefinitelyTriviallyComparable<StorageKey>);
    return std::string_view(reinterpret_cast<const char*>(this), sizeof(StorageKey));
  }

  bool operator==(const StorageKey& other) const {
    return KeyStringView() == other.KeyStringView();
  }

  auto CollectProperties() const {
    return smash::Properties(key_type, key_data, is_touched_marker);
  }

  bool IsTouchedMarkerKey() const {
    return is_touched_marker;
  }

  StorageKey GetTouchedMarkerKey() const {
    StorageKey key = *this;
    key.is_touched_marker = true;
    return key;
  }

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "StorageKey({}, {})", key_type, key_data);
  }

private:
  StorageKey(StorageKeyType key_type, StorageKeyData key_data)
  : key_type{key_type}, key_data{key_data} {}
};
PACKED_STRUCT_END

}  // namespace somnia

template <>
struct std::hash<somnia::StorageKey> {
  auto operator()(const somnia::StorageKey& key) const {
    // Use the byte-wise hash.
    static_assert(somnia::traits::IsDefinitelyTriviallyComparable<somnia::StorageKey>);
    return std::hash<std::string_view>{}(key.KeyStringView());
  }
};