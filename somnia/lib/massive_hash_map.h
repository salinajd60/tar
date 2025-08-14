#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/common.h"
#include "somnia/lib/wyhash.h"
#include <shared_mutex>

namespace somnia {

struct DefaultMassiveHashMapTraits {
  // If true, the hash map will require all modifying methods to take a lambda that gets called when
  // any iterator is moved.
  static constexpr bool kRequiresOnIteratorSetCallback = false;

  // We default to using wyhash.
  using HashSalt = wyhash::Salt;
  static constexpr HashSalt kDefaultHashSalt = wyhash::kDefaultSalt;
  template <typename Key>
  using Hasher = wyhash::hasher<Key>;
};

// Robin-hood hashing map optimised for reducing cold cache lines (i.e. for massive state).
template <typename Key, typename Value, typename Traits = DefaultMassiveHashMapTraits>
struct MassiveHashMap {
private:
  using Hasher = typename Traits::template Hasher<Key>;
  using HashSalt = typename Traits::HashSalt;

  PACKED_STRUCT_START
  struct SlotMetadata {
    static SlotMetadata EmptyMetadata() {
      return SlotMetadata{0};
    }

    static SlotMetadata EndMarkerMetadata() {
      return SlotMetadata{1};
    }

    static SlotMetadata FullMetadata(std::uint32_t psl) {
      DEBUG_ASSERT(psl < std::numeric_limits<std::uint32_t>::max() - 2);
      return SlotMetadata{psl + 2};
    }

    bool IsEndMarker() const {
      return value == 1;
    }

    bool IsFull() const {
      return value >= 2;
    }

    std::size_t GetProbeSequenceLength() const {
      DEBUG_ASSERT(value >= 2);
      return value - 2;
    }

    bool operator==(const SlotMetadata& other) const {
      return value == other.value;
    }

    bool operator!=(const SlotMetadata& other) const {
      return value != other.value;
    }

  private:
    std::uint32_t value;

    SlotMetadata(std::uint32_t value) : value{value} {}
  };
  PACKED_STRUCT_END
  static_assert(alignof(SlotMetadata) == 1);

  PACKED_STRUCT_START
  struct SlotData {
    Key key;
    Value value;
  };
  PACKED_STRUCT_END

  PACKED_STRUCT_START
  struct Slot {
    // We start with empty slots.
    Slot() : metadata{SlotMetadata::EmptyMetadata()} {}

    ~Slot() {
      // Set the slot to empty before we destruct it, which will destroy the slot data if it is
      // full.
      SetMetadata(SlotMetadata::EmptyMetadata());
    }

    // We cannot copy slots.
    Slot(const Slot&) = delete;
    Slot& operator=(const Slot&) = delete;

    // But we can move them, which potentially moves the actual SlotData.
    Slot(Slot&& other) noexcept {
      *this = std::move(other);
    }

    Slot& operator=(Slot&& other) noexcept {
      // Set the metadata to match the other slot.
      SetMetadata(other.metadata);

      if (metadata.IsFull()) {
        // And if the slot is full, move the slot data from the other slot.
        GetSlotData() = std::move(other.GetSlotData());
      }

      return *this;
    }

    void SetMetadata(SlotMetadata new_metadata) {
      if (metadata.IsFull() && !new_metadata.IsFull()) {
        // We are currently full and are moving to no longer be full. Destruct the slot data in
        // place.
        GetSlotData().~SlotData();
      } else if (!metadata.IsFull() && new_metadata.IsFull()) {
        // We are currently not full and are moving to be full. Construct the slot data in place.
        new (data_memory.data()) SlotData;
      }

      // And update the metadata.
      metadata = new_metadata;
    }

    SlotMetadata GetMetadata() const {
      return metadata;
    }

    // This gets the SlotData, but it will point to uninitialised memory if the slot is not full.
    SlotData& GetUnsafeSlotData() {
      return *reinterpret_cast<SlotData*>(data_memory.data());
    }

    SlotData& GetSlotData() {
      DEBUG_ASSERT(metadata.IsFull());
      return *reinterpret_cast<SlotData*>(data_memory.data());
    }

    const SlotData& GetSlotData() const {
      DEBUG_ASSERT(metadata.IsFull());
      return *reinterpret_cast<const SlotData*>(data_memory.data());
    }

  private:
    SlotMetadata metadata = SlotMetadata::EmptyMetadata();
    // We store the slot as raw bytes so that we can construct and destruct the elements when the
    // slot is set to full.
    std::array<std::uint8_t, sizeof(SlotData)> data_memory;
  };
  PACKED_STRUCT_END

public:
  struct IteratorBase {
    IteratorBase& operator++() {
      DEBUG_ASSERT(current_slot->GetMetadata().IsFull());
      current_slot++;
      SkipEmpty();
      return *this;
    }

    friend bool operator==(const IteratorBase& a, const IteratorBase& b) {
      return a.current_slot == b.current_slot;
    }

    friend bool operator!=(const IteratorBase& a, const IteratorBase& b) {
      return !(a == b);
    }

  protected:
    Slot* current_slot;

    IteratorBase(Slot* current_slot) : current_slot{current_slot} {}

    void SkipEmpty() {
      while (!current_slot->GetMetadata().IsFull() && !current_slot->GetMetadata().IsEndMarker()) {
        current_slot++;
      }
    }
  };

  struct Iterator : public IteratorBase {
    SlotData& operator*() const {
      DEBUG_ASSERT(this->current_slot->GetMetadata().IsFull());
      return this->current_slot->GetSlotData();
    }

    SlotData* operator->() const {
      DEBUG_ASSERT(this->current_slot->GetMetadata().IsFull());
      return &this->current_slot->GetSlotData();
    }

  private:
    friend struct MassiveHashMap;
    Iterator(Slot* current_slot) : IteratorBase(current_slot) {}
  };

  struct ConstIterator : public IteratorBase {
    friend struct MassiveHashMap;

    const SlotData& operator*() const {
      DEBUG_ASSERT(this->current_slot->GetMetadata().IsFull());
      return this->current_slot->GetSlotData();
    }

    const SlotData* operator->() const {
      DEBUG_ASSERT(this->current_slot->GetMetadata().IsFull());
      return &this->current_slot->GetSlotData();
    }

    friend struct MassiveHashMap;
    ConstIterator(const Slot* current_slot) : IteratorBase(const_cast<Slot*>(current_slot)) {}
  };

  // The map can be configured to always require a callback on each method which can change any
  // iterator. This is a marker struct used to indicate no callback, which will throw an error
  // if it is attempted to be called.
  struct NoOnIteratorSetCallback {};

  MassiveHashMap(HashSalt hasher_salt = Traits::kDefaultHashSalt)
  : MassiveHashMap(hasher_salt, 2) {};

  MassiveHashMap(HashSalt hasher_salt, std::size_t load_factor)
  : hasher_salt{hasher_salt}, load_factor{load_factor} {
    DEBUG_ASSERT(load_factor >= 1);
    // We set up enough capacity for 1 element at construction, to avoid empty checks in the
    // methods.
    capacity_mask = 0;
    slots.resize(2);
    slots[0].SetMetadata(SlotMetadata::EmptyMetadata());
    slots[1].SetMetadata(SlotMetadata::EndMarkerMetadata());
    DEBUG_ASSERT(capacity() == 1);
  }

  static constexpr std::uint64_t EstimateBytesUsedForNumElements(std::size_t load_factor,
                                                                 std::size_t num_elements) {
    return num_elements * load_factor * sizeof(Slot);
  }

  FORCE_INLINE void prefetch(const Key& key) const {
    // Hash the key.
    std::size_t hash = HashKey(key);

    // Create the probe sequence.
    ProbeSequence slot_probe_sequence{hash, capacity_mask};

    // Prefetch two slots.
    PrefetchByteRangeToL1Cache<2 * sizeof(Slot)>(&slots[slot_probe_sequence.offset()]);
  }

  FORCE_INLINE Iterator find(const Key& key) {
    DEBUG_ASSERT(slots.size() > 0);

    // Hash the key.
    std::size_t hash = HashKey(key);

    // Create the probe sequence.
    ProbeSequence slot_probe_sequence{hash, capacity_mask};

    // Lookup the first slot.
    Slot& first_slot = slots[slot_probe_sequence.offset()];

    // Prefetch the value, and see if the first slot is full. This executes the memory read before
    // we generate the key.
    absl::PrefetchToLocalCache(&slots[slot_probe_sequence.offset()].GetUnsafeSlotData().key);
    absl::PrefetchToLocalCache(&slots[slot_probe_sequence.offset()].GetUnsafeSlotData().value);
    absl::PrefetchToLocalCache(&slots[slot_probe_sequence.offset() + 1].GetUnsafeSlotData().key);
    absl::PrefetchToLocalCache(&slots[slot_probe_sequence.offset() + 1].GetUnsafeSlotData().value);

    // Then see if the first slot is a match.
    if (LIKELY(first_slot.GetMetadata().IsFull() && key == first_slot.GetSlotData().key)) {
      // This is the element.
      return Iterator{&first_slot};
    }

    if (UNLIKELY(!first_slot.GetMetadata().IsFull())) {
      return end();
    }

    // The first slot did not match. Carry on iterating until we find our key or the end of the
    // sequence.
    for (std::size_t i = 0;; i++) {
      Slot& slot = slots[slot_probe_sequence.offset()];

      // We have already checked the first slot, so only check the second.
      if (LIKELY(i > 0 && slot.GetMetadata().IsFull() && key == slot.GetSlotData().key)) {
        // This is the element.
        return Iterator{&slot};
      }

      if (LIKELY(!slot.GetMetadata().IsFull())) {
        // We have reached the end of the probe sequence.
        return end();
      }

      if (slot_probe_sequence.sequence_length() > slot.GetMetadata().GetProbeSequenceLength()) {
        // This key would have a higher probe sequence length than the one in this slot, meaning it
        // would have got replaced on insertion. This means that this key does not exist.
        return end();
      }

      // Follow the probe sequence.
      slot_probe_sequence.next();
      assert(slot_probe_sequence.sequence_length() <= capacity() && "full table!");
    }
  }

  FORCE_INLINE ConstIterator find(const Key& key) const {
    // `find` does not modify the map, so we can just use the same implementation.
    Iterator it = const_cast<MassiveHashMap<Key, Value, Traits>*>(this)->find(key);
    return ConstIterator(it.current_slot);
  }

  FORCE_INLINE Value& at(const Key& key) {
    auto it = find(key);
    RELEASE_ASSERT(it != end());
    return it->value;
  }

  FORCE_INLINE const Value& at(const Key& key) const {
    auto it = find(key);
    RELEASE_ASSERT(it != end());
    return it->value;
  }

  std::size_t count(const Key& key) const {
    auto it = find(key);
    return it != end() ? 1 : 0;
  }

  template <typename OnIteratorSetCallback = NoOnIteratorSetCallback>
  void erase(const Key& key, OnIteratorSetCallback&& on_iterator_set_callback = {}) {
    static_assert(Traits::kRequiresOnIteratorSetCallback ==
                  !std::is_same_v<OnIteratorSetCallback, NoOnIteratorSetCallback>);

    Iterator it = find(key);
    if (UNLIKELY(it == end())) {
      // Nothing to erase.
      return;
    }

    DEBUG_ASSERT(it.current_slot->GetSlotData().key == key);
    erase(it, std::forward<OnIteratorSetCallback>(on_iterator_set_callback));
  }

  template <typename OnIteratorSetCallback = NoOnIteratorSetCallback>
  void erase(Iterator it, OnIteratorSetCallback&& on_iterator_set_callback = {}) {
    static_assert(Traits::kRequiresOnIteratorSetCallback ==
                  !std::is_same_v<OnIteratorSetCallback, NoOnIteratorSetCallback>);

    // We erase by using robin hood "backward shifting". The slot is removed, and then we shift
    // backwards all following slots until the first slot with a probe sequence length of zero,
    // or an empty slot.
    std::size_t current_slot_index = it.current_slot - slots.data();
    DEBUG_ASSERT(current_slot_index < capacity());
    while (true) {
      Slot& current_slot = slots[current_slot_index & capacity_mask];
      Slot& next_slot = slots[(current_slot_index + 1) & capacity_mask];
      if (!next_slot.GetMetadata().IsFull() ||
          next_slot.GetMetadata().GetProbeSequenceLength() == 0) {
        // We can stop shifting, and just mark the current slot as empty, which will also destruct
        // the slot data.
        current_slot.SetMetadata(SlotMetadata::EmptyMetadata());

        // And update the map size.
        DEBUG_ASSERT(current_size > 0);
        current_size--;
        return;
      } else {
        // We need to shift next_slot down to current_slot.
        current_slot = std::move(next_slot);

        // And decrementing the probe sequence length.
        DEBUG_ASSERT(current_slot.GetMetadata().GetProbeSequenceLength() > 0);
        current_slot.SetMetadata(
            SlotMetadata::FullMetadata(current_slot.GetMetadata().GetProbeSequenceLength() - 1));

        if constexpr (Traits::kRequiresOnIteratorSetCallback) {
          on_iterator_set_callback(Iterator(&current_slot));
        }

        // And move to the next slot.
        current_slot_index++;
      }
    }
  }

  void print() {
    for (std::size_t i = 0; i < slots.size(); i++) {
      auto& slot = slots[i];
      spdlog::info("Slot index {}  is set {}  psl {}", i, slot.GetMetadata().IsFull(),
                   slot.GetMetadata().IsFull() ? slot.GetMetadata().GetProbeSequenceLength() : -1);
    }
  }

  template <typename OnIteratorSetCallback = NoOnIteratorSetCallback>
  Iterator insert(const Key& key, Value input_value,
                  OnIteratorSetCallback on_iterator_set_callback = {}) {
    static_assert(Traits::kRequiresOnIteratorSetCallback ==
                  !std::is_same_v<OnIteratorSetCallback, NoOnIteratorSetCallback>);

    // Make sure we have enough space for this element.
    EnsureCapacity(current_size + 1, std::forward<OnIteratorSetCallback>(on_iterator_set_callback));

    // Setup the new slot.
    Slot new_slot;
    new_slot.SetMetadata(SlotMetadata::FullMetadata(0));
    new_slot.GetSlotData().value = std::move(input_value);
    new_slot.GetSlotData().key = key;

    // Hash the key.
    std::size_t hash = HashKey(key);

    // Create the probe sequence.
    ProbeSequence slot_probe_sequence{hash, capacity_mask};

    // Keep track of if we made any swap during the insertion.
    bool made_any_swap = false;

    while (true) {
      Slot& existing_slot = slots[slot_probe_sequence.offset()];

      if (UNLIKELY(existing_slot.GetMetadata().IsFull() &&
                   key == existing_slot.GetSlotData().key)) {
        // This key already exists. Just update the value.
        existing_slot.GetSlotData().value = std::move(new_slot.GetSlotData().value);
        // This should never happen if we have made any swap, as the key we are now inserting was
        // removed as part of this call.
        DEBUG_ASSERT(!made_any_swap);
        return Iterator(&existing_slot);
      }

      if (LIKELY(!existing_slot.GetMetadata().IsFull())) {
        // This is a free space for this element. Add it.
        existing_slot = std::move(new_slot);
        current_size++;
        if constexpr (Traits::kRequiresOnIteratorSetCallback) {
          // The iterator for this slot has been set.
          on_iterator_set_callback(Iterator(&existing_slot));
        }

        if (UNLIKELY(made_any_swap)) {
          // We made a swap as part of this insertion, meaning this isn't actually the originally
          // inserted value. Return the correct iterator by finding the original value.
          return find(key);
        } else {
          // We have not made any swaps, so this is the iterator for our original key.
          DEBUG_ASSERT(existing_slot.GetSlotData().key == key);
          return Iterator(&existing_slot);
        }
      }

      // This slot is full. Compare this insertion's sequence length with this slot's probe sequence
      // length.
      if (new_slot.GetMetadata().GetProbeSequenceLength() >
          existing_slot.GetMetadata().GetProbeSequenceLength()) {
        // The element we are wanting to insert is now at a higher PSL than this slot. i.e. it is
        // 'poorer' than the slot.
        //
        // We need to swap the data we are trying to insert into this slot, and then continue the
        // probe sequence with the data in this slot.
        std::swap(new_slot, existing_slot);
        made_any_swap = true;
        if constexpr (Traits::kRequiresOnIteratorSetCallback) {
          // The iterator for this slot has now changed.
          on_iterator_set_callback(Iterator(&existing_slot));
        }
      }

      // Follow the probe sequence.
      new_slot.SetMetadata(
          SlotMetadata::FullMetadata(new_slot.GetMetadata().GetProbeSequenceLength() + 1));
      slot_probe_sequence.next();
      assert(slot_probe_sequence.sequence_length() <= capacity() && "full table!");
    }
  }

  template <typename OnIteratorSetCallback = NoOnIteratorSetCallback>
  void reserve(std::size_t num_elements, OnIteratorSetCallback&& on_iterator_set_callback = {}) {
    static_assert(Traits::kRequiresOnIteratorSetCallback ||
                  std::is_same_v<OnIteratorSetCallback, NoOnIteratorSetCallback>);

    EnsureCapacity(current_size + num_elements,
                   std::forward<OnIteratorSetCallback>(on_iterator_set_callback));
  }

  void clear() {
    // Make every slot empty.
    for (auto& slot : slots) {
      slot.SetMetadata(SlotMetadata::EmptyMetadata());
    }

    // And set the last slot to be the end marker, so the iterator doesn't skip past it.
    slots.back().SetMetadata(SlotMetadata::EndMarkerMetadata());

    // And reduce the size to zero.
    current_size = 0;
  }

  // If resizing is disallowed, the program will crash if the map ends up needing to be resized.
  void set_allow_resizing(bool new_allow_resizing) {
    allow_resizing = new_allow_resizing;
  }

  std::size_t size() const {
    return current_size;
  }

  std::size_t capacity() const {
    return capacity_mask + 1;
  }

  Iterator begin() {
    DEBUG_ASSERT(slots.size() >= 1);
    Iterator iterator(slots.data());
    iterator.SkipEmpty();
    return iterator;
  }

  Iterator end() {
    DEBUG_ASSERT(slots.size() >= 1);
    DEBUG_ASSERT(slots.size() == capacity() + 1);
    return Iterator{&slots.back()};
  }

  ConstIterator begin() const {
    DEBUG_ASSERT(slots.size() >= 1);
    ConstIterator iterator(slots.data());
    iterator.SkipEmpty();
    return iterator;
  }

  ConstIterator end() const {
    DEBUG_ASSERT(slots.size() >= 1);
    DEBUG_ASSERT(slots.size() == capacity() + 1);
    return ConstIterator{&slots.back()};
  }

private:
  class ProbeSequence {
  public:
    ProbeSequence(std::size_t hash, std::size_t mask) : mask{mask}, start{hash} {
      DEBUG_ASSERT(((mask + 1) & mask) == 0 && "not a mask");
    }

    ALLOW_OVERFLOW std::size_t offset() const {
      return (start + index) & mask;
    }

    void next() {
      index++;
    }

    std::size_t sequence_length() const {
      return index;
    }

  private:
    std::size_t mask;
    std::size_t start;
    std::size_t index = 0;
  };

  HashSalt hasher_salt;
  // This is always capacity() - 1.
  std::size_t capacity_mask = 0;
  std::size_t current_size = 0;
  std::size_t load_factor;
  std::size_t size_required_for_rehash = 0;
  std::vector<Slot> slots;
  bool allow_resizing = true;

  template <typename OnIteratorSetCallback = NoOnIteratorSetCallback>
  void EnsureCapacity(std::size_t size, OnIteratorSetCallback&& on_iterator_set_callback = 0) {
    static_assert(Traits::kRequiresOnIteratorSetCallback ||
                  std::is_same_v<OnIteratorSetCallback, NoOnIteratorSetCallback>);
    if (size < size_required_for_rehash) {
      // No need to rehash.
      return;
    }

    if (!allow_resizing) {
      // We have been instructed not to allow resizing. Crash.
      RELEASE_ASSERT(allow_resizing);
    }

    // Currently use a steep exponential growth.
    std::size_t size_to_allow_for = size * 2;

    // We need to rehash. Create a new map with the updated capacity and then emplace all elements
    // in this map.
    std::size_t minimum_capacity = size_to_allow_for * load_factor;
    std::size_t required_capacity_bits = 1;
    while ((1ull << required_capacity_bits) < minimum_capacity) {
      required_capacity_bits++;
    }
    // The capacity must be 2^n.
    std::size_t new_capacity = 1ull << required_capacity_bits;

    // Create the new map.
    MassiveHashMap<Key, Value, Traits> new_map{hasher_salt};
    new_map.load_factor = load_factor;
    new_map.current_size = 0;
    new_map.capacity_mask = new_capacity - 1;
    new_map.size_required_for_rehash = size_to_allow_for;

    // Resize the slots to capacity + 1.
    new_map.slots.clear();
    new_map.slots.resize(new_capacity + 1);

    // And set the last slot to be the end marker, so the iterator doesn't skip past it.
    new_map.slots.back().SetMetadata(SlotMetadata::EndMarkerMetadata());

    // Iterate through the elements of this hash map, adding them to the new one.
    for (auto it = begin(); it != end(); ++it) {
      Slot& slot = *it.current_slot;
      // Pass in the on_iterator_set callback to the new map inserts.
      new_map.insert(slot.GetSlotData().key, std::move(slot.GetSlotData().value),
                     on_iterator_set_callback);
    }

    // And then change this to the new map.
    std::swap(*this, new_map);

    // And validate the slots.
    DEBUG_ASSERT(slots.size() == capacity() + 1);
    for (std::size_t i = 0; i < capacity(); i++) {
      DEBUG_ASSERT(slots[i].GetMetadata() != SlotMetadata::EndMarkerMetadata());
    }
    DEBUG_ASSERT(slots.back().GetMetadata() == SlotMetadata::EndMarkerMetadata());
  }

  std::uint64_t HashKey(const Key& key) const {
    return Hasher{}(key, hasher_salt);
  }
};

}  // namespace somnia
