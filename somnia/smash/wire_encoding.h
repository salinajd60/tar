#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/traits.h"

namespace somnia::smash::detail {

// This encoding is similar to varints but uses a different format. It is described here:
// https://news.ycombinator.com/item?id=40426666 and here: https://docs.rs/vint64/1.0.1/vint64/.
//
// The encoding format places the continuation bits first, followed by the integer data. For
// example:
// - A 1-byte value (< 128) of '0xxxxxxx' would be encoded as `xxxxxxx1`.
// - A 3-byte value (>= 128) of 'zzzzzzzz yyyyyyyy xxxxxxxx' would be encoded as:
// `xxxxx100 yyyyyyyy zzzzzzzz`.
//
// The prefix is placed in the least significant bits, and the value is encoded in little-endian
// order.
//
// This arrangement allows for more efficient skipping of varints during decoding, which is
// generally the most common operation.
//
// It is considered valid to have a 9-byte encoded value (00000000 followed by all 64 bits of the
// value). However, we do not support encoding this size (we only allow encoding up to
// `kMaxEncodableValue` bits). We do support decoding this size to generate more efficient encoding
// assembly while allowing for more efficient skipping assembly.
struct PackedInt {
  std::uint64_t data;
  std::uint64_t num_bytes;

  static constexpr std::size_t kMaxNumEncodableBytes = 8;
  static constexpr std::size_t kMaxEncodableValue = (1ull << 7 * kMaxNumEncodableBytes) - 1;

  FORCE_INLINE ByteSpanConst GetBuffer() const {
    return {reinterpret_cast<const std::uint8_t*>(&data), num_bytes};
  }

  FORCE_INLINE static constexpr std::size_t NumEncodedBytesForValue(std::uint64_t value) {
    DEBUG_ASSERT(value <= kMaxEncodableValue);

    if (LIKELY(value < 128)) {
      return 1;
    } else {
      return NumEncodedBytesForValueAssumingNonZero(value);
    }
  }

  FORCE_INLINE static constexpr std::size_t
  NumEncodedBytesForValueAssumingNonZero(std::uint64_t value) {
    DEBUG_ASSERT(value <= kMaxEncodableValue);
    DEBUG_ASSERT(value != 0);

    // 7-bits of payload occupy one encoded byte, so we need to know how many multiples of 7
    // chunks we need.
    //
    // `__builtin_clzl` is undefined if we pass in zero, hence the assumption that this method
    // makes.
    std::uint64_t num_bits_used = 64 - __builtin_clzl(value);
    std::uint64_t num_chunks_required = (num_bits_used + 6) / 7;
    return num_chunks_required;
  }

  FORCE_INLINE static constexpr PackedInt EncodeValue(std::uint64_t value) {
    if (LIKELY(value < 128)) {
      // We use 1-byte for these values. This covers the zero case which is special cased here and
      // below.
      std::uint64_t encoded_value = (value << 1) | 1;
      return PackedInt{encoded_value, 1};
    }

    // Find the number of bytes that we need to encode.
    std::uint64_t num_encoded_bytes = NumEncodedBytesForValueAssumingNonZero(value);

    // Then encode the value.
    std::uint64_t encoded_value = ((value << 1) | 1) << (num_encoded_bytes - 1);
    return PackedInt{encoded_value, num_encoded_bytes};
  }

  // We can tell the number of bytes that were encoded from the first encoded byte. This will be
  // between 1 and 9 bytes.
  FORCE_INLINE static constexpr std::size_t
  NumEncodedBytesFromEncodedPrefix(std::uint8_t encoded_prefix) {
    return std::countr_zero(encoded_prefix) + 1;
  }

  // `data` must be `NumEncodedBytesFromEncodedPrefix` bytes long, based on the first byte.
  FORCE_INLINE static constexpr std::uint64_t DecodeValue(ByteSpanConst data) {
    // Find the number of encoded bytes.
    std::size_t num_encoded_bytes = data.size();

    if (UNLIKELY(num_encoded_bytes == 9)) {
      // When it was encoded with 9 bytes, the prefix must be all zeros, and the value comes from
      // the last 8 bytes.
      DEBUG_ASSERT(data[0] == 0);
      std::uint64_t value;
      memcpy(&value, &data[1], 8);
      return value;
    }

    // Otherwise load the encoded bytes onto an integer.
    std::uint64_t encoded_value = 0;
    memcpy(&encoded_value, data.data(), data.size());

    // Bit shift to remove the encoded bytes prefix.
    encoded_value >>= num_encoded_bytes;

    // Then mask out the encoded bytes.
    encoded_value &= (1ull << (num_encoded_bytes * 7)) - 1;

    return encoded_value;
  }
};

static constexpr std::size_t kPaddingRequiredInEncoderStorage = 8;

using WireEncoderCursor = std::uint8_t*;

template <typename PrefixVersionsTupleTemplate = std::tuple<>>
struct DynamicWireEncoderStorage {
  // The storage can contain a set of versions which the user is wishing to encode versioned
  // property sets with.
  using PrefixVersionsTuple = PrefixVersionsTupleTemplate;
  PrefixVersionsTuple user_versions_tuple;

  FORCE_INLINE ByteSpanConst GetBuffer(WireEncoderCursor cursor) const {
    return ByteSpanConst(storage_with_padding.data(), NumBytesEncoded(cursor));
  }

  // This encoder is reset after this call.
  FORCE_INLINE void MoveIntoVector(WireEncoderCursor& cursor, std::vector<std::uint8_t>& output) {
    // Move the storage into the output, but also move the output into the storage, in case it is
    // allocated and we can re-use it.
    storage_with_padding.resize(NumBytesEncoded(cursor));
    std::swap(output, storage_with_padding);
    storage_with_padding.clear();
    storage_end = nullptr;
    Reset(cursor);
  }

  FORCE_INLINE std::uint64_t NumBytesEncoded(WireEncoderCursor cursor) const {
    return static_cast<std::size_t>(cursor - storage_with_padding.data());
  }

  // Moves the cursor to the start of the storage of the encoder.
  FORCE_INLINE void Reset(WireEncoderCursor& cursor) {
    if (UNLIKELY(storage_with_padding.size() > 16 * 1024 * 1024)) {
      // If the storage has got very large, we free the allocation and start again. This is to avoid
      // enormous buffers being left in the encoders, and the overhead of allocation will be hidden
      // behind these large types regardless.
      storage_with_padding.clear();
      storage_with_padding.shrink_to_fit();
      storage_end = nullptr;
      cursor = nullptr;
    } else {
      // Reset keeping the same allocation.
      cursor = storage_with_padding.data();
    }
  }

  template <bool AssumeEncoderCapacity>
  FORCE_INLINE void EnsureRemainingCapacity(WireEncoderCursor& cursor, std::size_t bytes) {
    if constexpr (AssumeEncoderCapacity) {
      DEBUG_ASSERT(NumBytesEncoded(cursor) + bytes + kPaddingRequiredInEncoderStorage <=
                   storage_with_padding.size());
      DEBUG_ASSERT(cursor + bytes <= storage_end);
    } else {
      if (UNLIKELY(reinterpret_cast<std::uintptr_t>(cursor) + bytes >
                   reinterpret_cast<std::uintptr_t>(storage_end))) {
        // Grow the buffer.
        std::size_t num_bytes_read = NumBytesEncoded(cursor);
        storage_with_padding.resize(num_bytes_read + bytes + 256 +
                                    kPaddingRequiredInEncoderStorage);
        cursor = storage_with_padding.data() + num_bytes_read;
        storage_end = storage_with_padding.data() + storage_with_padding.size() -
            kPaddingRequiredInEncoderStorage;
      }
    }
  }

  void TrimToNumBytes(WireEncoderCursor& cursor, std::size_t num_bytes) {
    RELEASE_ASSERT(num_bytes <= NumBytesEncoded(cursor));
    cursor = storage_with_padding.data() + num_bytes;
  }

  FORCE_INLINE void OverwriteBytes(WireEncoderCursor cursor, std::size_t byte_offset,
                                   ByteSpanConst data) {
    // We must have already encoded enough bytes.
    DEBUG_ASSERT(NumBytesEncoded(cursor) >= byte_offset + data.size());
    memcpy(&storage_with_padding[byte_offset], data.data(), data.size());
  }

  FORCE_INLINE constexpr void ResizeByteSlice(WireEncoderCursor& cursor, std::size_t byte_offset,
                                              std::size_t from_size, std::size_t to_size) {
    // We must have already encoded enough bytes.
    DEBUG_ASSERT(NumBytesEncoded(cursor) >= byte_offset + from_size);
    DEBUG_ASSERT(from_size != to_size);
    if (to_size < from_size) {
      // We are shrinking the slice. Erase the missing data from the storage buffer, up to the
      // current cursor.
      std::size_t total_num_bytes_before = NumBytesEncoded(cursor);
      std::memmove(storage_with_padding.data() + byte_offset + to_size,
                   storage_with_padding.data() + byte_offset + from_size,
                   total_num_bytes_before - byte_offset - from_size);

      // And reduce the number of bytes that we have.
      cursor = storage_with_padding.data() + total_num_bytes_before - from_size + to_size;
    } else {
      // We are growing the slice. Insert the missing data into the storage buffer, up to the
      // current cursor.
      DEBUG_ASSERT(to_size > from_size);
      std::size_t total_num_bytes_before = NumBytesEncoded(cursor);
      std::memmove(storage_with_padding.data() + byte_offset + to_size,
                   storage_with_padding.data() + byte_offset + from_size,
                   total_num_bytes_before - byte_offset - from_size);

      // And increase the number of bytes that we have.
      cursor = storage_with_padding.data() + total_num_bytes_before + to_size - from_size;
    }

    // Update our storage pointer, as we have modified the storage array.
    storage_end = storage_with_padding.data() + storage_with_padding.size() -
        kPaddingRequiredInEncoderStorage;
  }

private:
  std::vector<std::uint8_t> storage_with_padding;
  // We track the pointer to the end of our valid storage, not including the padding of
  // `kPaddingRequiredInEncoderStorage` bytes.
  //
  // When `storage_with_padding` is empty, this is nullptr.
  WireEncoderCursor storage_end = nullptr;
};

template <std::size_t NumBytes>
struct StaticWireEncoderStorage {
  FORCE_INLINE ByteSpanConst GetBuffer(WireEncoderCursor cursor) const {
    return ByteSpanConst(storage.data(), NumBytesEncoded(cursor));
  }

  FORCE_INLINE std::uint64_t NumBytesEncoded(WireEncoderCursor cursor) const {
    return static_cast<std::size_t>(cursor - storage.data());
  }

  FORCE_INLINE void Reset(WireEncoderCursor& cursor) {
    cursor = storage.data();
  }

  template <bool AssumeEncoderCapacity>
  FORCE_INLINE void EnsureRemainingCapacity(WireEncoderCursor& cursor, std::size_t bytes) {
    static_assert(AssumeEncoderCapacity);
    DEBUG_ASSERT(NumBytesEncoded(cursor) + bytes <= storage.size());
  }

private:
  std::array<std::uint8_t, NumBytes + kPaddingRequiredInEncoderStorage> storage;
};

// This is the class actually used to encode values onto the wire. This can be reused and the memory
// will be reused.
template <typename StorageType>
struct WireEncoder {
  // The encoder stores it's storage.
  StorageType storage;

  template <typename... Args>
  explicit WireEncoder(Args&&... args) : storage{std::forward<Args>(args)...} {}

  template <bool AssumeEncoderCapacity>
  inline void WriteBytes(WireEncoderCursor& cursor, const void* pointer, std::size_t bytes) {
    storage.template EnsureRemainingCapacity<AssumeEncoderCapacity>(cursor, bytes);
    PotentiallyZeroMemcpy(cursor, pointer, bytes);
    cursor += bytes;
  }

  template <bool AssumeEncoderCapacity>
  FORCE_INLINE void SkipBytes(WireEncoderCursor& cursor, std::size_t num_bytes) {
    storage.template EnsureRemainingCapacity<AssumeEncoderCapacity>(cursor, num_bytes);
    cursor += num_bytes;
  }

  template <std::uint64_t kValue, bool AssumeEncoderCapacity>
  FORCE_INLINE void WriteCompileTimePackedInt(WireEncoderCursor& cursor) {
    constexpr auto encoded_packed_int = PackedInt::EncodeValue(kValue);
    FORCE_COMPILE_TIME_EVAL(encoded_packed_int.data);
    FORCE_COMPILE_TIME_EVAL(encoded_packed_int.num_bytes);
    storage.template EnsureRemainingCapacity<AssumeEncoderCapacity>(cursor,
                                                                    encoded_packed_int.num_bytes);
    std::memcpy(cursor, &encoded_packed_int.data, encoded_packed_int.num_bytes);
    cursor += encoded_packed_int.num_bytes;
  }

  template <bool AssumeEncoderCapacity>
  FORCE_INLINE void WriteRuntimePackedInt(WireEncoderCursor& cursor, std::uint64_t value) {
    // Encode the packed int.
    PackedInt packed_int = PackedInt::EncodeValue(value);

    // Ensure we have capacity for the maximum number of bytes we can write, 8.
    storage.template EnsureRemainingCapacity<AssumeEncoderCapacity>(cursor, 8);

    // Then write the encoded chunks onto our cursor. We are guaranteed to have at least
    // `kPaddingRequiredInStorage` left in storage, so it doesn't matter that we overwrite the real
    // number of chunks that we need.
    memcpy(cursor, &packed_int.data, 8);

    // Then advance the cursor by the number of chunks that we have.
    cursor += packed_int.num_bytes;
  }
};

using WireDecoderCursor = const std::uint8_t*;

// This is the class used to decode values off the wire.
struct WireDecoder {
  WireDecoder(ByteSpanConst packet)
  : packet_start(packet.data()), packet_end(packet.data() + packet.size()) {}

  void Reset(WireDecoderCursor& cursor) const {
    cursor = packet_start;
  }

  std::size_t BytesRemaining(WireDecoderCursor cursor) const {
    DEBUG_ASSERT(cursor <= packet_end);
    return static_cast<std::size_t>(packet_end - cursor);
  }

  std::size_t BytesRead(WireDecoderCursor cursor) const {
    DEBUG_ASSERT(cursor <= packet_end);
    return static_cast<std::size_t>(cursor - packet_start);
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE bool HasEnoughBytes(WireDecoderCursor cursor, std::size_t num_bytes) const {
    auto begin = reinterpret_cast<std::uintptr_t>(cursor);
    auto end = reinterpret_cast<std::uintptr_t>(packet_end);
    DEBUG_ASSERT(begin <= end);

    if constexpr (AssumeEnoughBytes) {
      DEBUG_ASSERT(num_bytes <= end - begin);
      return true;
    } else {
      return num_bytes <= end - begin;
    }
  }

  FORCE_INLINE const void* ReadBytes(WireDecoderCursor& cursor, std::size_t bytes) const {
    DEBUG_ASSERT(HasEnoughBytes<false>(cursor, bytes));
    const void* pointer = cursor;
    cursor += bytes;
    return pointer;
  }

  FORCE_INLINE void SkipToByteIndex(WireDecoderCursor& cursor, std::size_t byte_index) const {
    DEBUG_ASSERT(byte_index >= BytesRead(cursor));
    DEBUG_ASSERT(byte_index <= (packet_end - packet_start));
    cursor = packet_start + byte_index;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE bool SkipBytes(WireDecoderCursor& cursor, std::size_t num_bytes) const {
    if (!HasEnoughBytes<AssumeEnoughBytes>(cursor, num_bytes)) {
      return false;
    }

    cursor += num_bytes;
    return true;
  }

  inline bool ReadPackedInt(WireDecoderCursor& cursor, std::uint64_t& output) const {
    // Use the first byte to determine how many bytes are in this packed int.
    if (UNLIKELY(!HasEnoughBytes<false>(cursor, 1))) {
      // We don't even have enough data to read the first byte.
      return false;
    }

    // Read the first byte.
    std::uint8_t encoded_prefix = *cursor;

    // Determine the number of encoded bytes.
    std::size_t num_encoded_bytes = PackedInt::NumEncodedBytesFromEncodedPrefix(encoded_prefix);

    // See if we have this much space.
    if (UNLIKELY(!HasEnoughBytes<false>(cursor, num_encoded_bytes))) {
      return false;
    }

    // Decode from these bytes.
    output = PackedInt::DecodeValue(ByteSpanConst(cursor, cursor + num_encoded_bytes));

    // And skip the bytes, knowing we now have space.
    SkipBytes<true>(cursor, num_encoded_bytes);
    return true;
  }

  template <std::uint64_t kValue, bool AssumeEnoughBytes>
  FORCE_INLINE bool CompareNextPackedIntCompileTime(WireDecoderCursor cursor) const {
    // If our compile time packed int is N bytes long, and the encoded packed int is M bytes long,
    // we can check to see if the compile time packed int byte matches the next N bytes.
    //
    // This is because, if M != N, then the first byte will not match, and if M == N then we are
    // checking all encoded bytes anyway.
    constexpr auto encoded_packed_int = PackedInt::EncodeValue(kValue);
    FORCE_COMPILE_TIME_EVAL(encoded_packed_int.data);
    FORCE_COMPILE_TIME_EVAL(encoded_packed_int.num_bytes);
    if (!HasEnoughBytes<AssumeEnoughBytes>(cursor, encoded_packed_int.num_bytes)) {
      // We do not have enough bytes to match our compile time packed int.
      return false;
    }

    // We have enough bytes. Bytewise check against our compile time packed int.
    return std::memcmp(cursor, &encoded_packed_int.data, encoded_packed_int.num_bytes) == 0;
  }

  template <std::uint64_t kValue, bool AssumeEnoughBytes>
  FORCE_INLINE bool SkipPackedIntCompileTime(WireDecoderCursor& cursor) const {
    constexpr std::size_t num_bytes =
        FORCE_COMPILE_TIME_EVAL(PackedInt::NumEncodedBytesForValue(kValue));
    if (!HasEnoughBytes<AssumeEnoughBytes>(cursor, num_bytes)) {
      return false;
    }

    cursor += num_bytes;
    return true;
  }

  FORCE_INLINE bool TrySkipPackedIntRuntime(WireDecoderCursor& cursor) const {
    if (UNLIKELY(!HasEnoughBytes<false>(cursor, 9))) {
      // We cannot read 9 bytes ahead, as we are near the end of our packet. This is our slow path
      // (as a packed int can be up to 9 bytes long). We no inline it to get it out of the assembly
      // hot path.
      return [&]() NO_INLINE {
        std::uint64_t value;
        return ReadPackedInt(cursor, value);
      }();
    }

    // We know we can read 9 bytes ahead. Load the next byte, the first byte of the encoded packed
    // int.
    std::uint8_t encoded_prefix = *cursor;

    // Then extract the number of encoded bytes from this. This is guaranteed to be between 1 and 9,
    // even for invalid inputs.
    std::size_t num_encoded_bytes = PackedInt::NumEncodedBytesFromEncodedPrefix(encoded_prefix);
    DEBUG_ASSERT(num_encoded_bytes >= 1);
    DEBUG_ASSERT(num_encoded_bytes <= 9);

    // And skip this directly. We know we can because this because we have already checked for 9
    // bytes of space. And skip this directly. We know we can because this because we have already
    // checked for 9 bytes of space.
    cursor += num_encoded_bytes;
    return true;
  }

private:
  const std::uint8_t* packet_start;
  const std::uint8_t* packet_end;
};

}  // namespace somnia::smash::detail