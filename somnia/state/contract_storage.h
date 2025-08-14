#pragma once

#include "somnia/ice/common.h"
#include "somnia/ice/resource_manager.h"
#include "somnia/lib/blake.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/keccak.h"

namespace somnia {

// A storage key in the EVM is always either:
// 1. The result of a SHA3 hash: SHA3(hashed_payload)
// 2. A "small" integer, say < 2^64: small_int
// 3. A "large" integer, say >= 2^64: large_int
//
// Due to the cryptographic strength of SHA3, we can guarantee that (1) and (2) are entirely
// disjoint. These types of keys will never map to the same storage key.
//
// (3), however, is disjoint with (2) but not guaranteed to be disjoint with (1). A program could
// SLOAD an integer or user input which matches the SHA3 key of an existing slot. In this case, we
// need to return the same value.
//
// We therefore define each slot as one of three types:
// Type A: The key is a small_int.
// Type B: The key is not a small_int, and the slot was _first_ created from a SHA3(hashed_payload)
//         key.
// Type C: The key is not a small_int, and the slot was _first_ created from a "raw" large_int
//         key.
//
// We store these slots in three separate maps:
// 1. The type A map. This is from small_int -> value.
// 2. The type B map. This is from CheapHash(hashed_payload) -> value.
// 3. The type C map. This is from large_int -> value.
//
// But, given an SLOAD of a large_int, how do we know if the slot is type B or C. Equally, given
// an SLOAD of a SHA3(hashed_payload), it could still refer to a slot of type C.
//
// For each type B slot, we store an entry in a separate map, (4), from SHA3(hashed_payload) ->
// CheapHash(hashed_payload).
//
// Then, if we get an SLOAD with a SHA3(hashed_payload) key, we:
// * First check if CheapHash(hashed_payload) exists in map (2). If it does, this key is guaranteed
//   to be type B.
// * If CheapHash(hashed_payload) is not in map (2), we know it is not a type B slot, but we need to
//   check if it is a type C slot. We do this by seeing if SHA3(hashed_payload) is in map (3).
// * If it is also not in map (3), this means this is a new slot, and we insert
//   CheapHash(hashed_payload) into map (2), as well as the mapping from SHA3(hashed_payload) ->
//   CheapHash(hashed_payload) in map (4).
//
// If we get an SLOAD with a large_int key, we:
// * First check if large_int is in map (3). If it is, this key is guaranteed to be type C.
// * If large_int is not in map (3), we need to determine if it is a type B slot (i.e. the
//   large_int is itself an existing SHA3 hash). We do this by looking in map (4), finding the
//   CheapHash(hashed_payload) for this type B slot, and then using that to look in map (2).
// * If large_int is not in map (4), this is a new slot, and we insert it into map (3).
//
// In practice, Solidity state layout rules means that "raw" large_int keys is very rare, and the
// vast majority of slots will be type A or B. This means that the vast majority of accesses to
// existing slots will not need to calculate SHA3, a huge performance win.
//
// This does, however, require the EVM virtual machine to not SHA3 hash values immediately when
// asked, but instead to 'lazily' evaluate the hash only when it is used. This let's us capitalise
// on these performance wins by noticing when we are SLOADing a hashed value before we actually
// compute the hash. This requires static analysis or additional runtime stack metadata and checks.
//
// ## Cheap hash
//
// So what do we choose for our "CheapHash" function?
//
// This must be a cryptographically collision resistent hash for this system to be safe, however
// it does not need to be SHA3, so it can be computationally cheaper. It also has no requirement
// for uniform output, only that it is impossible to find matching outputs.
//
// Solidity uses small and fixed integer keys for it's non dynamically sized storage data, and
// it uses a SHA3/Keccak256 hash for dynamically size storage.
//
// For example, a mapping with an integer key will load a slot with SHA3(integer_key .
// mapping_index) where mapping_index is a fixed small constant identifying the mapping in the
// program.
//
// We optimise our cheap hash for this case. Specifically, we define the input as either
// "matching" or "non matching", where these cases are exactly disjoint.
//
// An input is "matching" if it is 64 bytes in length, the first 9 bytes are zero, and bytes 32
// to 62 are also zero. Note that this applies to all Solidity mappings which are in the first
// 2^16th mapping of that program, and whos keys fit in 23 bytes (notably including Addresses).
//
// For "matching" inputs, we then return a 0 byte followed by bytes 9 to 32 concatenated with
// bytes 62 to 64.
//
// For "non matching" inputs, we use the BLAKE3 hash of the input. These cases are differentiated
// for us when used as StorageKeys.
//
// Within matching inputs, there is a direct bit correspondance in the output, meaning it is
// impossible to forge the same output with a different input. For "non matching" inputs, the same
// property comes from the properties of BLAKE3, a secure crytographic hash.
//
// When used as a ContractKey, we differentiate between the matched and non-matched cases with a
// control byte, meaning somebody cannot forge the non-matched case with a malicious matched input.
//
// https://docs.soliditylang.org/en/v0.8.7/internals/layout_in_storage.html
//
// ## Keys into the contract storage IceDB
//
// We are now needing to store four different maps, each with different keys. However, instead of
// having four different IceDBs, with separate caching, snapshotting, we store them all in a single
// IceDB, with a 32-byte key. We then have a 32-byte key encoding scheme which uniquely packs the
// different key types of each map, in a collision resistent way. We also include the contract
// AccountID in this key, as the storage slots are scoped to each contract. We then also
// differentiate in this encoding scheme between a "matched" and a "non-matched" CheapHash,
// described above.
//
// The different key types are therefore:
//
// 1. Map A: (account_id, small_int) where small_int fits in 64 bits.
// 2. Map B with a matching cheap hash: (account_id, Matched25BytesFromCheapHash(hashed_payload))
// 3. Map B with a non-matching cheap hash: (account_id, hashed_payload) where `hashed_payload`
//    needs to be collision resistent to all of those bytes.
// 4. Map C: (account_id, large_int) where large_int needs the full 256 bits.
// 5. Map B index: (account_id, SHA3(hashed_payload))
//
// The encoded format must be collision resistent, but we also don't need to use the same local hash
// map hash function for all of them, as we always know the key type when looking up the key. We can
// optimise this hash map hasher for each key type.
//
struct ContractStorage {
  enum class MapType : std::uint8_t {
    TYPE_A_MAP = 0,
    TYPE_B_MAP_WITH_MATCHED_PAYLOAD = 1,
    TYPE_B_MAP_WITH_NON_MATCHED_PAYLOAD = 2,
    TYPE_C_MAP = 3,
    TYPE_B_INDEX = 4,
  };

  // For this to be safe, we must guarantee you cannot generate SHA3's with all zeros except this
  // number of bits.
  static constexpr uint256 kSmallIntegerLimit = static_cast<uint256>(1) << 64;

  // This is described above, but a hashed payload "matches" the cheap hash if it is 64 bytes long,
  // bytes [0, 10) are zero, and bytes [32, 62) are zero.
  static bool HashedPayloadMatchesCheapHash(ByteSpanConst hashed_payload) {
    if (UNLIKELY(hashed_payload.size() != 64)) {
      return false;
    }

    // Load the 64 bytes of data into two uint256 integers.
    std::array<uint256, 2> data_integers;
    static_assert(sizeof(data_integers) == 64);
    memcpy(data_integers.data(), hashed_payload.data(), 64);

    // Then AND the data with a mask to check the bits that are required to be zero. uint256s are
    // little endian.
    constexpr std::array<uint256, 2> kMask = {(static_cast<uint256>(1) << (10 * 8)) - 1,
                                              ~(static_cast<uint256>(0xFFFF) << (30 * 8))};
    std::array<uint256, 2> result;
    result[0] = data_integers[0] & kMask[0];
    result[1] = data_integers[1] & kMask[1];

    // And only return true if that masked data is zero.
    return result[0] == 0 && result[1] == 0;
  }

  // This is the key which is actually stored in the database. It packs the different types of keys
  // into 32 bytes in different ways depending on the key type.
  PACKED_STRUCT_START
  struct ContractKey {
    // We break the 32-bytes into 64-bit components so when we hash the key with
    // wyhash::FastHashComponents, clang doesn't spill the components to the stack.
    std::uint64_t data_a = 0;
    std::uint64_t data_b = 0;
    std::uint64_t data_c = 0;
    std::uint64_t data_d = 0;

    void SetMapTypeByte(MapType map_type) {
      // We very intentionally use bitwise arithmetic here, instead of storing the byte directly,
      // due to a CPU feature called "store-to-load forwarding":
      //
      // When the CPU executes an instruction to store a register to memory, that instruction
      // retires (completes) before that value has actually been written to the L1 cache. The CPU
      // instead places the store on a queue called the "store queue", which is asynchronously
      // flushed to cache.
      //
      // But what happens if you read that same value in a later instruction? Very old CPUs would
      // detect this, and stall until the write has been flushed out of the store queue and into the
      // cache, and then execute the read. More modern CPUs, however, implement what is called
      // "store-to-load forwarding", where the value is read directly out of the store queue,
      // avoiding the need to stall.
      //
      // There are, however, situations where this fails. Modern AMD chips, for example, will fail
      // to forward stores if the most recent store does not itself contain all of the bytes
      // required by the load. On some other CPUs, a load of a different size to the store is enough
      // to fail the forward. These failures can be very expensive, stalling the read until the
      // memory is flushed to cache.
      //
      // In this case, the hot contract read code is constructing this `ContractKey`, and then very
      // soon after reading the `data_*` 64-bit values in order to generate the hash (using the
      // `IceDeterministicHasher` specialisation for `ContractKey`). If we use a memory store here,
      // there is a store of a single byte (a `movb`) to the final byte of `data_d`. This then
      // causes a store-to-load forwarding hazard when reading the full 8 bytes of `data_d` into the
      // hashing code.
      //
      // Constructing `data_d` entirely in registers via bitwise arithmetic avoids this hazard
      // even when `data_d` gets spilled into the stack, as that store will be forwarded to the load
      // in the hashing code. This speeds up the entire SLOAD/SSTORE speed by ~30% for hot storage
      // slots.
      data_d &= (1ull << 56) - 1;
      data_d |= (static_cast<std::uint64_t>(map_type) << 56);
    }

    MapType GetMapType() const {
      return static_cast<MapType>(data_d >> 56);
    }

    static ContractKey FromPayloadHashAndMapType(const Hash& hash, MapType map_type) {
      // Copy in the hash.
      ContractKey key;
      static_assert(sizeof(key) == sizeof(hash));
      memcpy(&key, &hash, sizeof(key));

      // And set the control byte.
      key.SetMapTypeByte(map_type);
      return key;
    }

    static ContractKey TypeAKey(AccountId account_id, std::uint64_t integer_value) {
      // We lay out type A keys as follows:
      // * Bytes [0, 8): little endian integer_value
      // * Bytes [8, 25): zeros.
      // * Bytes [24, 30): little endian account ID.
      // * Bytes [30]: zero.
      // * Bytes [31]: MapType::TYPE_A_MAP.
      ContractKey key;
      key.data_a = integer_value;
      static_assert(kMaxAccountId < (1ull << (6 * 8)));
      key.data_d = account_id;
      key.SetMapTypeByte(MapType::TYPE_A_MAP);
      return key;
    }

    static ContractKey TypeBWithMatchingPayloadKey(AccountId account_id,
                                                   ByteSpanConst hashed_payload) {
      DEBUG_ASSERT(hashed_payload.size() == 64);

      // We lay out type B keys that "match" the cheap hash as follows:
      // * Bytes [0, 6): little endian account ID.
      // * Bytes [6, 8): the last two bytes from the second part of the matched hash payload.
      // * Bytes [8, 31): the 23 bytes from the first part of the matched hash payload.
      // * Bytes [31]: MapType::TYPE_B_MAP_WITH_MATCHED_PAYLOAD
      ContractKey key;

      // Copy in the account ID.
      static_assert(kMaxAccountId < (1ull << (6 * 8)));
      key.data_a = account_id;

      // Copy in the last two bytes of the hashed payload.
      std::uint64_t last_two_bytes;
      memcpy(&last_two_bytes, &hashed_payload[56], 8);
      // If this is a hashed payload, these values must not overlap on any bits (as hashed_payload
      // bytes 56 to 62 are zero).
      DEBUG_ASSERT(!HashedPayloadMatchesCheapHash(hashed_payload) ||
                   (account_id & last_two_bytes) == 0);
      key.data_a = key.data_a | last_two_bytes;

      // Copy in 24 bytes of the matched hash payload, despite us only needing 23. This helps clang
      // keep the key construction in registers, due to these being loaded into 8-byte values. We
      // set the final byte below.
      static_assert(sizeof(key.data_b) == 8);
      static_assert(sizeof(key.data_c) == 8);
      static_assert(sizeof(key.data_d) == 8);
      memcpy(&key.data_b, &hashed_payload[9], 8);
      memcpy(&key.data_c, &hashed_payload[9 + 8], 8);
      memcpy(&key.data_d, &hashed_payload[9 + 16], 8);

      // Then set the final byte.
      key.SetMapTypeByte(MapType::TYPE_B_MAP_WITH_MATCHED_PAYLOAD);

      return key;
    }

    static Optional<std::array<std::uint8_t, 64>>
    RecoverHashedPayloadFromTypeBMatchingKey(const ContractKey& key) {
      if (key.GetMapType() != MapType::TYPE_B_MAP_WITH_MATCHED_PAYLOAD) {
        // This was the wrong key type.
        return std::nullopt;
      }

      // This was a type B "matching" key, so we can recover the hashed payload which will have been
      // hashed.
      std::array<std::uint8_t, 64> hashed_payload = {};

      // Copy out the first 23-byte chunk from the first half of the hashed payload.
      memcpy(&hashed_payload[9], &key.data_b, 23);

      // Copy out the last two bytes.
      memcpy(&hashed_payload[62], reinterpret_cast<const std::uint8_t*>(&key.data_a) + 6, 2);
      return hashed_payload;
    }

    static ContractKey TypeBWithNonMatchingPayloadKey(AccountId account_id,
                                                      ByteSpanConst hashed_payload) {
      // We lay out type B keys that did _not_ match the cheap hash as follows:
      // * Bytes [0, 31): smash::HashCombine(account_id, hashed_payload)[0, 31)
      // * Bytes [31]: MapType::TYPE_B_MAP_WITH_NON_MATCHED_PAYLOAD
      Hash hash = smash::HashCombine(account_id, hashed_payload);
      return FromPayloadHashAndMapType(hash, MapType::TYPE_B_MAP_WITH_NON_MATCHED_PAYLOAD);
    }

    static ContractKey TypeCKey(AccountId account_id, uint256 large_integer) {
      // We lay out type C keys as follows:
      // * Bytes [0, 31): smash::HashCombine(account_id, large_integer)[0, 31)
      // * Bytes [31]: MapType::TYPE_C_MAP
      Hash hash = smash::HashCombine(account_id, large_integer);
      return FromPayloadHashAndMapType(hash, MapType::TYPE_C_MAP);
    }

    static ContractKey TypeBIndexKey(AccountId account_id, Hash sha3_hash) {
      // We lay out type B index keys as follows:
      // * Bytes [0, 31): smash::HashCombine(account_id, sha3_hash)[0, 31)
      // * Bytes [31]: MapType::TYPE_B_INDEX
      Hash hash = smash::HashCombine(account_id, sha3_hash);
      return FromPayloadHashAndMapType(hash, MapType::TYPE_B_INDEX);
    }

    bool operator==(const ContractKey& other) const {
      return data_a == other.data_a && data_b == other.data_b && data_c == other.data_c &&
          data_d == other.data_d;
    }

    auto CollectProperties() const {
      return smash::Properties(data_a, data_b, data_c, data_d);
    }

    template <typename Output>
    auto FormatTo(Output output) const {
      return fmt::format_to(output, "ContractKey(a:{}, b:{}, c:{}, d:{})", data_a, data_b, data_c,
                            data_d);
    }
  };
  PACKED_STRUCT_END

  // This is the value stored for each storage slot.
  PACKED_STRUCT_START
  struct ContractValue {
    uint256 value = 0;

    bool operator==(const ContractValue& other) const {
      return value == other.value;
    }

    auto CollectProperties() const {
      return smash::Properties(value);
    }
  };
  PACKED_STRUCT_END

  template <typename ResourceManager = ice::NoOpResourceManager>
  static Result<uint256>
  ReadHashedKey(const VersionedProtocolParameters& versioned_parameters,
                ByteSpanConst hashed_payload, AccountId contract_account_id,
                struct WorldStateModifier& world_state,
                ResourceManager& resource_manager = ice::kDefaultNoOpResourceManager);
  template <typename ResourceManager = ice::NoOpResourceManager>
  static Result<uint256>
  ReadIntegerKey(const VersionedProtocolParameters& versioned_parameters, const uint256& key,
                 AccountId contract_account_id, WorldStateModifier& world_state,
                 ResourceManager& resource_manager = ice::kDefaultNoOpResourceManager);
  // These write methods return the value before the write.
  template <typename ResourceManager = ice::NoOpResourceManager>
  static Result<uint256>
  WriteHashedKey(const VersionedProtocolParameters& versioned_parameters,
                 ByteSpanConst hashed_payload, AccountId contract_account_id,
                 WorldStateModifier& world_state, uint256 new_value,
                 ResourceManager& resource_manager = ice::kDefaultNoOpResourceManager);
  template <typename ResourceManager = ice::NoOpResourceManager>
  static Result<uint256>
  WriteIntegerKey(const VersionedProtocolParameters& versioned_parameters, const uint256& key,
                  AccountId contract_account_id, WorldStateModifier& world_state, uint256 new_value,
                  ResourceManager& resource_manager = ice::kDefaultNoOpResourceManager);
  // If a transaction calls `ReadHashedKey` or `WriteHashedKey`, and it is accessing a type B slot,
  // only the type B key will be accessed, not the type B index key. This means that the latter
  // would not be added to the pre-state for that transaction. If we are then replaying from a
  // pre-state, and we attempt to call `LookupIntegerKey`, the type B index entry will not exist,
  // causing the read to incorrectly fail. During a replay from a pre-state, any caller wishing to
  // call `LookupIntegerKey` must call this beforehand. This is called from the SLOAD and SSTORE
  // implementations.
  static void AllowHashedKeyToBeLookedUpFromRecording(ByteSpanConst hashed_payload,
                                                      AccountId contract_account_id,
                                                      WorldStateModifier& world_state);
  template <typename DatabaseType>
  static Optional<uint256> LookupIntegerKey(const uint256& value, AccountId contract_account_id,
                                            DatabaseType&& world_state);

private:
  template <bool kMutableAccess, typename ResourceManager>
  static Result<Optional<std::conditional_t<kMutableAccess, uint256&, const uint256&>>>
  GetHashedKeyReference(ByteSpanConst hashed_payload, AccountId contract_account_id,
                        WorldStateModifier& world_state, ResourceManager& resource_manager);
  template <bool kMutableAccess, typename ResourceManager>
  static Result<Optional<std::conditional_t<kMutableAccess, uint256&, const uint256&>>>
  GetIntegerKeyReference(const uint256& key, AccountId contract_account_id,
                         WorldStateModifier& world_state, ResourceManager& resource_manager);
  template <typename ResourceManager>
  static Result<uint256&>
  CreateHashedKey(ByteSpanConst hashed_payload, AccountId contract_account_id,
                  WorldStateModifier& world_state, ResourceManager& resource_manager);
  template <bool kMutableAccess, typename ResourceManager>
  static Result<uint256&> CreateIntegerKey(const VersionedProtocolParameters& versioned_parameters,
                                           const uint256& key, AccountId contract_account_id,
                                           WorldStateModifier& world_state,
                                           ResourceManager& resource_manager);
  template <bool kMutableAccess, typename ResourceManager>
  static Result<Optional<std::conditional_t<kMutableAccess, ContractValue&, const ContractValue&>>>
  LookupInWorldState(const ContractKey& key, WorldStateModifier& world_state,
                     ResourceManager& resource_manager);
};

// Specialise the ContractKey hasher to use `wyhash::FastHashComponents`.
template <>
struct ice::IceDeterministicHasher<ContractStorage::ContractKey> {
  std::uint64_t operator()(const ContractStorage::ContractKey& value,
                           const ice::IceLocalSalt& salt) {
    return wyhash::FastHashComponents(value.data_a, value.data_b, value.data_c, value.data_d, salt);
  }
};

}  // namespace somnia