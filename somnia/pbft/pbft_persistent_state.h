#pragma once

#include "pbft_round.h"
#include "pbft_types.h"
#include "somnia/storage/storage_database.h"
#include "somnia/storage/storage_key.h"

namespace somnia {
namespace pbft {

// The PbftPersistentState is where all state which needs to be persisted is kept. The state is
// saved into the StorageDatabase after every tick, so that it is saved across node restarts.
//
// This is very important to be persisted, as it avoids a node signing conflicting votes if it has
// restarted.
struct PbftPersistentState {
  // This is state stored for each checkpoint. This lives on the SequenceState.
  struct CheckpointState {
    SequenceNumber sequence_number;
    // These messages have not been validated.
    OrderedMap<Address, CheckpointMessage> received_checkpoint_messages;
    Optional<CheckpointQuorumCertificate> checkpoint_quorum_certificate;
    Optional<Hash> cumulative_request_batch_hash;
    bool has_sent_checkpoint_message = false;

    auto CollectProperties() const {
      return smash::Properties(sequence_number, received_checkpoint_messages,
                               checkpoint_quorum_certificate, cumulative_request_batch_hash,
                               has_sent_checkpoint_message);
    }
  };

  // This is state stored for each sequence number, including the checkpoint state and the PBFT
  // rounds per view.
  struct SequenceState {
    SequenceNumber sequence_number;
    CheckpointState checkpoint_state;
    OrderedMap<ViewNumber, std::unique_ptr<PbftRound>> rounds;

    // This is stored transiently (i.e. not in Smash) so that we can determine if the state has
    // changed since it was brought in from the storage database.
    std::vector<std::uint8_t> serialised_format_on_disk;

    SequenceState() = default;
    SequenceState(SequenceNumber sequence_number)
    : sequence_number{sequence_number}, checkpoint_state{sequence_number} {}

    auto CollectProperties() const {
      return smash::Properties(sequence_number, checkpoint_state, rounds);
    }
  };

  // This is state stored for each view.
  struct ViewState {
    ViewNumber view_number;
    bool has_timed_out = false;
    bool has_sent_leader_view_change_message = false;
    Optional<NewViewMessage> new_view_message_used_to_enter_view;

    // This is stored transiently (i.e. not in Smash) so that we can determine if the state has
    // changed since it was brought in from the storage database.
    std::vector<std::uint8_t> serialised_format_on_disk;

    auto CollectProperties() const {
      return smash::Properties(view_number, has_timed_out, has_sent_leader_view_change_message,
                               new_view_message_used_to_enter_view);
    }
  };

  PbftPersistentState(const PbftNetworkSetup& network_setup, StorageDatabase& storage_database)
  : network_setup{network_setup}, storage_database{storage_database} {}

  ~PbftPersistentState() {
    // Commit and free all data.
    CommitData(std::numeric_limits<ViewNumber>::max(), std::numeric_limits<SequenceNumber>::max());
  }

  SequenceState& GetOrCreateSequenceState(SequenceNumber sequence_number) {
    // Bring the value into the cache, which may not exist.
    BringSequenceStateIntoCache(sequence_number);

    // Create the sequence state it if it does not exist.
    if (!sequence_state_cache.at(sequence_number)) {
      // This is the first time we are creating this sequence number. There are various parts of
      // this module which loop through sequence numbers until they hit the first sequence number
      // with no sequence state, and we need to make sure those iterations do not miss out on this
      // sequence number. We therefore ensure that all sequence numbers prior to this one have a
      // persistent state. To do this we can simply run backwards until we hit a sequence number
      // with persistent state.
      for (std::int64_t sequence_number_to_check = static_cast<std::int64_t>(sequence_number) - 1;
           sequence_number_to_check >= 0; sequence_number_to_check--) {
        if (HasSequenceState(sequence_number_to_check)) {
          // This sequence number exists, so we can stop looking for empty sequence numbers.
          break;
        }

        // Create this sequence number's persistent state.
        BringSequenceStateIntoCache(sequence_number_to_check);
        sequence_state_cache.at(sequence_number_to_check) =
            std::make_unique<SequenceState>(sequence_number_to_check);
      }

      // Then create the original sequence number.
      sequence_state_cache.at(sequence_number) = std::make_unique<SequenceState>(sequence_number);
    }

    return *sequence_state_cache.at(sequence_number);
  }

  bool HasSequenceState(SequenceNumber sequence_number) {
    // Bring the value into the cache, which may not exist.
    BringSequenceStateIntoCache(sequence_number);

    // Then load the cached value.
    const std::unique_ptr<SequenceState>& sequence_state = sequence_state_cache.at(sequence_number);

    return sequence_state != nullptr;
  }

  ViewState& GetOrCreateViewState(ViewNumber view_number) {
    // Bring the value into the cache, which may not exist.
    BringViewStateIntoCache(view_number);

    // Then load the cached value.
    std::unique_ptr<ViewState>& view_state = view_state_cache.at(view_number);

    // And create it if it does not exist.
    if (!view_state) {
      view_state = std::make_unique<ViewState>(view_number);
    }

    return *view_state;
  }

  bool HasViewState(ViewNumber view_number) {
    // Bring the value into the cache, which may not exist.
    BringViewStateIntoCache(view_number);

    // Then load the cached value.
    const std::unique_ptr<ViewState>& view_state = view_state_cache.at(view_number);

    return view_state != nullptr;
  }

  void CommitData(Optional<ViewNumber> minimum_view_number_to_cache,
                  Optional<SequenceNumber> minimum_sequence_number_to_cache) {
    // Write all values to disk.
    std::vector<SequenceNumber> sequence_numbers_to_evict;
    for (const auto& [sequence_number, sequence_state] : sequence_state_cache) {
      if (sequence_state) {
        // This value exists. Ensure it is saved.
        SetStorageValue(*sequence_state, sequence_number);
      }

      if (minimum_sequence_number_to_cache && sequence_number < *minimum_sequence_number_to_cache) {
        sequence_numbers_to_evict.emplace_back(sequence_number);
      }
    }
    std::vector<ViewNumber> view_numbers_to_evict;
    for (const auto& [view_number, view_state] : view_state_cache) {
      if (view_state) {
        // This value exists. Ensure it is saved.
        SetStorageValue(*view_state, view_number);
      }

      if (minimum_view_number_to_cache && view_number < *minimum_view_number_to_cache) {
        view_numbers_to_evict.emplace_back(view_number);
      }
    }

    // Evict any old values.
    for (SequenceNumber sequence_number : sequence_numbers_to_evict) {
      sequence_state_cache.erase(sequence_number);
    }
    for (ViewNumber view_number : view_numbers_to_evict) {
      view_state_cache.erase(view_number);
    }
  }

private:
  // This is stored into the storage database to differentiate the keys, so the values must remain
  // stable.
  enum class TypeId {
    SEQUENCE = 0,
    VIEW = 1,
    kNumValues = 2,
  };

  PbftNetworkSetup network_setup;
  StorageDatabase& storage_database;
  // If the unique_ptrs are empty, it means the values are known not to exist (either in the dirty
  // state or in the database).
  UnorderedMap<SequenceNumber, std::unique_ptr<SequenceState>> sequence_state_cache;
  UnorderedMap<ViewNumber, std::unique_ptr<ViewState>> view_state_cache;

  void BringSequenceStateIntoCache(SequenceNumber sequence_number) {
    // See if it exists in the cache.
    if (sequence_state_cache.count(sequence_number)) {
      return;
    }

    // The value is not in the cache. Look in the database.
    Optional<SequenceState> sequence_state = GetStorageValue<SequenceState>(sequence_number);
    if (sequence_state) {
      // The value exists. Load it into the cache.
      sequence_state_cache[sequence_number] =
          std::make_unique<SequenceState>(std::move(*sequence_state));
    } else {
      // The value does not exist. Load an empty pointer into the cache, so we can cache the fact it
      // does not exist.
      sequence_state_cache[sequence_number] = nullptr;
    }
  }

  void BringViewStateIntoCache(ViewNumber view_number) {
    // See if it exists in the cache.
    if (view_state_cache.count(view_number)) {
      return;
    }

    // The value is not in the cache. Look in the database.
    Optional<ViewState> view_state = GetStorageValue<ViewState>(view_number);
    if (view_state) {
      // The value exists. Load it into the cache.
      view_state_cache[view_number] = std::make_unique<ViewState>(std::move(*view_state));
    } else {
      // The value does not exist. Load an empty pointer into the cache, so we can cache the fact it
      // does not exist.
      view_state_cache[view_number] = nullptr;
    }
  }

  template <typename T, typename... KeyArgs>
  Optional<T> GetStorageValue(KeyArgs&&... key_args) {
    // Create the storage key.
    StorageKey storage_key = GetStorageKey<T>(std::forward<KeyArgs>(key_args)...);

    // Lookup the key.
    StorageValue serialised_value;
    if (storage_database.GetData(storage_key, serialised_value)) {
      // Deserialise the value.
      T value = smash::DeserialiseFromBufferChecked<T>(StringViewToByteSpan(serialised_value));

      // Set the serialised_format_on_disk to the serialised format.
      value.serialised_format_on_disk.assign(StringViewToByteSpan(serialised_value).begin(),
                                             StringViewToByteSpan(serialised_value).end());

      // And return the value.
      return value;
    } else {
      return std::nullopt;
    }
  }

  template <typename T, typename... KeyArgs>
  void SetStorageValue(T& value, KeyArgs&&... key_args) {
    // Serialise the value.
    ByteSpanConst serialised_value = smash::SerialiseToBuffer(value);

    // See if that matches the serialised_format_on_disk.
    if (SpanDeepEquals(serialised_value, value.serialised_format_on_disk)) {
      // The value has not changed.
      return;
    }

    // Create the storage key.
    StorageKey storage_key = GetStorageKey<T>(std::forward<KeyArgs>(key_args)...);

    // Set the key.
    storage_database.SetData(storage_key, serialised_value);

    // And update the serialised format on disk.
    value.serialised_format_on_disk.assign(serialised_value.begin(), serialised_value.end());
  }

  template <typename T, typename... KeyArgs>
  StorageKey GetStorageKey(KeyArgs&&... key_args) const {
    // Get the type ID.
    constexpr TypeId type_id = GetTypeId<std::decay_t<T>>();

    // Create the storage key.
    return StorageKey::HashCombinedKey(StorageKeyType::PBFT_PERSISTENT_STATE, type_id,
                                       network_setup.network_descriptor,
                                       std::forward<KeyArgs>(key_args)...);
  }

  template <typename T>
  static consteval TypeId GetTypeId() {
    if constexpr (std::is_same_v<T, SequenceState>) {
      return TypeId::SEQUENCE;
    }

    if constexpr (std::is_same_v<T, ViewState>) {
      return TypeId::VIEW;
    }

    RELEASE_ASSERT(false);
  }
};

}  // namespace pbft
}  // namespace somnia