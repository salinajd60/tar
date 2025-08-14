#pragma once

#include "somnia/lib/common.h"
#include "somnia/lib/traits.h"
#include "somnia/smash/type_traits.h"
#include "somnia/smash/wire_encoding.h"

namespace somnia::smash {

namespace detail {

// This type represents a non tombstoned property, and holds a reference to a specific instance of
// that property on a struct.
template <typename T>
struct PresentProperty {
  using ValueType = T;
  using ValueTypeTraits = SmashTypeTrait<ValueType>;
  static constexpr bool kIsTombstone = false;

  constexpr PresentProperty(const T& value) {
    // We store a non-const pointer to the value so that the decoder is able to edit it.
    value_pointer = const_cast<T*>(&value);
  }

  FORCE_INLINE T& GetValue() {
    return *value_pointer;
  }

private:
  T* value_pointer;
};

// This type represents a tombstone of a particular type.
template <typename T>
struct TombstoneProperty {
  using ValueType = T;
  using ValueTypeTraits = SmashTypeTrait<ValueType>;
  static constexpr bool kIsTombstone = true;
};

}  // namespace detail

namespace detail {

// This is a struct with all of the compile time information about a property, but no runtime
// reference. It is used in our compile time calculations.
template <typename Property>
struct PropertyTypeWrapper {
  using ValueType = typename Property::ValueType;
  using ValueTypeTraits = typename Property::ValueTypeTraits;
  static constexpr bool kIsTombstone = Property::kIsTombstone;
};

// And a way to convert a tuple of `Property` to a tuple of `PropertyTypeWrapper`.
template <typename Tuple>
struct PropertyTypeWrapperTuple;
template <typename... Properties>
struct PropertyTypeWrapperTuple<std::tuple<Properties...>> {
  using type = std::tuple<PropertyTypeWrapper<Properties>...>;
};

// This is the primitive that we use for a struct, which we just define as a set of properties. The
// call to `CollectProperties` on a user defined struct returns one of these.
//
// This internally holds a tuple of `PresentProperty` or `TombstoneProperty` types, the former of
// which holds references to members of an instance of the user struct.
template <typename PropertiesTupleType>
struct PropertySet {
  using PropertiesTuple = PropertiesTupleType;
  using PropertiesTypeTuple = typename PropertyTypeWrapperTuple<PropertiesTuple>::type;
  static constexpr std::size_t kNumProperties = std::tuple_size_v<PropertiesTuple>;
  template <typename>
  friend struct PropertySet;

  constexpr PropertySet(PropertiesTuple properties_tuple)
  : properties_tuple{std::move(properties_tuple)} {
    // Make sure every property is a valid type.
    ForEachPropertyType([](auto property, std::size_t) {
      static_assert(SmashTypeTrait<typename decltype(property)::ValueType>::kIsDefined,
                    "This is not a valid Smash type. Try adding CollectProperties.");
    });
  }

  template <std::size_t kNumProperties>
  auto PrefixedPropertySet() const {
    static_assert(kNumProperties <= std::tuple_size_v<PropertiesTuple>,
                  "Too many properties attempted to include in property set prefix");
    // Build a prefix tuple of the properties.
    auto prefixed_properties = TuplePrefix<kNumProperties>(properties_tuple);

    // And return this as a property set.
    return PropertySet<decltype(prefixed_properties)>(prefixed_properties);
  }

  template <std::size_t kNumProperties>
  using PrefixedPropertySetType =
      PropertySet<traits::GetPrefixedTuple<kNumProperties, PropertiesTupleType>>;

  // This will encode the property set into this wire encoder.
  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE void Encode(Encoder& encoder, WireEncoderCursor& input_cursor) {
    // Take a copy of the input cursor, then use that throughout the encoding. This allows the
    // compiler to keep the cursor in a register if this function does not end up inlined (the
    // compiler still won't inline FORCE_INLINE in some situations). This leads to more efficient
    // assembly when this function is not inlined.
    WireEncoderCursor cursor = input_cursor;

    // Then run the encode on this cursor.
    if constexpr (GetFullEncodedSizeStatus() == SizeStatus::KNOWN_AT_COMPILE_TIME) {
      EncodeCompileTimeKnownSize<Encoder, kTraits>(encoder, cursor);
    } else if constexpr (GetFullEncodedSizeStatus() == SizeStatus::KNOWN_UP_FRONT) {
      EncodeUpFrontKnownSize<Encoder, kTraits>(encoder, cursor);
    } else {
      EncodeUnknownSize<Encoder, kTraits>(encoder, cursor);
    }

    // And write back the cursor after we are finished.
    input_cursor = cursor;
  }

  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE void EncodeCompileTimeKnownSize(Encoder& encoder,
                                                       WireEncoderCursor& cursor) {
    static_assert(GetFullEncodedSizeStatus() == SizeStatus::KNOWN_AT_COMPILE_TIME);

    // Ensure capacity for the compile time size, we can assume there is capacity when we are
    // encoding.
    encoder.storage.template EnsureRemainingCapacity<kTraits.kAssumeEncoderCapacity>(
        cursor, GetFullEncodedSizeAtCompileTime());

    // Write in the packed properties bitset.
    encoder.template WriteCompileTimePackedInt<GetPropertiesBitset(), true>(cursor);

    // Write in the encoded properties size.
    encoder.template WriteCompileTimePackedInt<GetEncodedPropertiesSizeAtCompileTime(), true>(
        cursor);

    // Write in each property.
    ForEachPresentProperty([&](auto property, std::size_t) {
      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      ValueTypeTraits::template Encode<Encoder, kTraits.AssumingEncoderCapacity()>(
          encoder, cursor, property.GetValue());
    });
  }

  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE void EncodeUpFrontKnownSize(Encoder& encoder, WireEncoderCursor& cursor) {
    static_assert(GetFullEncodedSizeStatus() == SizeStatus::KNOWN_UP_FRONT);

    // Calculate the encoded size of the properties.
    std::size_t encoded_properties_size = GetEncodedPropertiesSizeUpFront();

    // Now we know the number of bytes which we will encode the properties with, we know an upper
    // bound to the number of bytes we will encode the full struct with, because we know the upper
    // bound of a packed int, and our encoded format is two packed ints followed by the encoded
    // properties.
    //
    // Ensure there is enough capacity for this number of bytes.
    if constexpr (!kTraits.kAssumeEncoderCapacity) {
      std::size_t encoded_struct_size_upper_bound =
          encoded_properties_size + 2 * PackedInt::kMaxNumEncodableBytes;
      encoder.storage.template EnsureRemainingCapacity<false>(cursor,
                                                              encoded_struct_size_upper_bound);
    }

    // And then encode the properties bitset, assuming enough capacity.
    encoder.template WriteCompileTimePackedInt<GetPropertiesBitset(), true>(cursor);

    // Then write the encoded properties size, assuming enough capacity.
    encoder.template WriteRuntimePackedInt<true>(cursor, encoded_properties_size);

#ifndef NDEBUG
    // Remember the byte offset before we encode the properties.
    std::size_t byte_offset_before_encoding = encoder.storage.NumBytesEncoded(cursor);
#endif

    // Then encode each present property, assuming space.
    ForEachPresentProperty([&](auto property, std::size_t) FORCE_INLINE_LAMBDA {
      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      ValueTypeTraits::template Encode<Encoder, kTraits.AssumingEncoderCapacity()>(
          encoder, cursor, property.GetValue());
    });

    // Check that the encoded size of the entire struct was what we expected.
    DEBUG_ASSERT(encoder.storage.NumBytesEncoded(cursor) ==
                 byte_offset_before_encoding + encoded_properties_size);
  }

  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE void EncodeUnknownSize(Encoder& encoder, WireEncoderCursor& cursor) {
    static_assert(GetFullEncodedSizeStatus() == SizeStatus::NOT_KNOWN);

    // Encode the properties bitset.
    encoder.template WriteCompileTimePackedInt<GetPropertiesBitset(), false>(cursor);

    // We don't know the encoded size before actually encoding the properties. We add a buffer of
    // zero bytes, that we then fill in with the packed int after encoding the value.
    //
    // But if the encoded size is a packed int, we don't actually know the encoded size of the
    // encoded size itself, so how many bytes space do we leave? We guess, by storing the last
    // encoded size for this exact property set type.
    static thread_local std::size_t previous_bytes_used_for_encoded_size = 2;
    std::size_t encoded_size_num_bytes_prediction = previous_bytes_used_for_encoded_size;

    // Skip this many previous bytes.
    std::size_t encoded_start_byte_index = encoder.storage.NumBytesEncoded(cursor);
    encoder.template SkipBytes<false>(cursor, encoded_size_num_bytes_prediction);

    // Then encode every present property.
    ForEachPresentProperty([&](auto property, std::size_t) FORCE_INLINE_LAMBDA {
      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      static_assert(!kTraits.kAssumeEncoderCapacity);
      ValueTypeTraits::template Encode<Encoder, kTraits>(encoder, cursor, property.GetValue());
    });

    // Then see how many bytes was encoded.
    DEBUG_ASSERT(encoder.storage.NumBytesEncoded(cursor) >=
                 encoded_start_byte_index + previous_bytes_used_for_encoded_size);
    std::size_t num_encoded_bytes = encoder.storage.NumBytesEncoded(cursor) -
        encoded_start_byte_index - encoded_size_num_bytes_prediction;

    // Then calculate the encoded size as a runtime packed int.
    PackedInt num_encoded_bytes_packed_int = PackedInt::EncodeValue(num_encoded_bytes);

    if (LIKELY(num_encoded_bytes_packed_int.num_bytes == encoded_size_num_bytes_prediction)) {
      // We guessed the packed int size correctly. Fill in the packed int data in the space that we
      // left.
      encoder.storage.OverwriteBytes(cursor, encoded_start_byte_index,
                                     num_encoded_bytes_packed_int.GetBuffer());
    } else {
      // We guessed the packed int size incorrectly. Correct the space that we left in the encoder.
      encoder.storage.ResizeByteSlice(cursor, encoded_start_byte_index,
                                      encoded_size_num_bytes_prediction,
                                      num_encoded_bytes_packed_int.num_bytes);

      // And then overwrite the bytes with our packed int.
      encoder.storage.OverwriteBytes(cursor, encoded_start_byte_index,
                                     num_encoded_bytes_packed_int.GetBuffer());

      // And then store the bytes we used for the encoded size, used for the next prediction.
      previous_bytes_used_for_encoded_size = num_encoded_bytes_packed_int.num_bytes;
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize, typename StructType>
  FLATTEN FORCE_INLINE bool Decode(StructType& struct_being_decoded, WireDecoder decoder,
                                   WireDecoderCursor& cursor) {
    if constexpr (GetFullEncodedSizeStatus() == SizeStatus::KNOWN_AT_COMPILE_TIME) {
      return DecodeCompileTimeKnownSize<AssumeCompileTimeSizeSpace, MustDecodeCompileTimeSize,
                                        StructType>(struct_being_decoded, decoder, cursor);
    } else {
      return DecodeUnknownSize(struct_being_decoded, decoder, cursor);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize, typename StructType>
  FLATTEN FORCE_INLINE bool DecodeCompileTimeKnownSize(StructType& struct_being_decoded,
                                                       WireDecoder decoder,
                                                       WireDecoderCursor& cursor) {
    static_assert(GetFullEncodedSizeStatus() == SizeStatus::KNOWN_AT_COMPILE_TIME);

    // This struct has an encoded size which is known at compile time, assuming all of the encoded
    // properties for this struct and all nested structs match what we have locally.
    //
    // If this is the case, we can generate very optimised assembly by knowing at compile time the
    // exact position of each property (and each nested property).
    //
    // If, however, any property bitset does not match in this struct or any nested structs, we do
    // not then know at compile time the exact layout of the encoded data. If this happens, we hit
    // a slow path.
    //
    // We first check to see if there is enough space in the decoder for our own compile time
    // size.
    if (UNLIKELY(!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(
            cursor, GetFullEncodedSizeAtCompileTime()))) {
      // We do not have enough space in the decoder for our compile time size. This could be
      // because the struct is not fully present in the decoder, or because it (or any nested
      // struct) was encoded with different properties to what we have locally.
      if constexpr (MustDecodeCompileTimeSize) {
        // We have been told we must decode our compile time size, which is now not possible.
        // Return false.
        return false;
      } else {
        // We do not know why we dont have enough space (whether that is legitimately not enough
        // space or because any property mismatches). Hit the slow path.
        return DecodeSlowPath(struct_being_decoded, decoder, cursor);
      }
    }

    // We know we have enough space in the decoder for our compile time size. Check to see if the
    // properties bitset matches on this struct. From now on we can assume decode space iff we
    // know we are sticking to our compile time size.
    if (UNLIKELY((!decoder.CompareNextPackedIntCompileTime<GetPropertiesBitset(), true>(cursor)))) {
      // This struct was encoded with different properties to what we have locally.
      if constexpr (MustDecodeCompileTimeSize) {
        // We have been told we must decode our compile time size, which may not be the case if we
        // are decoding different properties. Return false.
        return false;
      } else {
        // Hit the slow path.
        return DecodeSlowPath(struct_being_decoded, decoder, cursor);
      }
    }

    // Remember the cursor before we decode, in case we need to hit the slow path.
    WireDecoderCursor cursor_at_start = cursor;

    // The properties bitset matches. Skip it.
    decoder.SkipPackedIntCompileTime<GetPropertiesBitset(), true>(cursor);

    // The properties bitset matches. We then need to skip the packed encoded length. All of our
    // properties exactly match, so if we locally know the encoded size at compile time, then
    // this will also be true for the encoded struct, so we know how many bytes to skip.
    decoder.SkipPackedIntCompileTime<GetEncodedPropertiesSizeAtCompileTime(), true>(cursor);

    // Then decode the non tombstone properties, asking them to assume enough space for their
    // compile time size, as well as to fail if they may end up decoding a different amount to
    // their compile time size (i.e. a nested struct which was encoded with different
    // properties).
    bool any_property_failed = false;
    ForEachPresentProperty([&](auto property, std::size_t) FORCE_INLINE_LAMBDA {
      if (any_property_failed) {
        // A previous property failed. Stop.
        return;
      }

      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      if (!ValueTypeTraits::template Decode<true, true>(decoder, cursor, property.GetValue())) {
        any_property_failed = true;
      }
    });

    if (LIKELY(!any_property_failed)) {
      // The properties were successfully decoded.
      return true;
    } else {
      // One of the properties failed, or knew it would not decode it's compile time size (in the
      // case of a nested struct with different properties).
      if constexpr (MustDecodeCompileTimeSize) {
        // We have been told to only decode our compile time size, so this is a failure.
        return false;
      } else {
        // Reset the cursor and hit the slow path.
        cursor = cursor_at_start;
        return DecodeSlowPath(struct_being_decoded, decoder, cursor);
      }
    }
  }

  template <typename StructType>
  FLATTEN FORCE_INLINE bool DecodeUnknownSize(StructType& struct_being_decoded, WireDecoder decoder,
                                              WireDecoderCursor& cursor) {
    static_assert(GetFullEncodedSizeStatus() == SizeStatus::KNOWN_UP_FRONT ||
                  GetFullEncodedSizeStatus() == SizeStatus::NOT_KNOWN);

    // This struct has an encoded size which is not known at compile time. Check the properties
    // bitset, without assuming space in the decoder.
    if (UNLIKELY(
            (!decoder.CompareNextPackedIntCompileTime<GetPropertiesBitset(), false>(cursor)))) {
      // This struct was encoded with different properties to what we locally have. Hit the slow
      // path.
      return DecodeSlowPath(struct_being_decoded, decoder, cursor);
    }

    // This struct was encoded with the same properties as we locally have. We therefore compile
    // time know which property is a tombstone or not, as well as the type of each property, and can
    // decode all properties directly.
    //
    // We are now ready to decode. First skip the (matching) properties bitset.
    if (UNLIKELY((!decoder.SkipPackedIntCompileTime<GetPropertiesBitset(), false>(cursor)))) {
      return false;
    }

    // We then need to skip the packed encoded length.
    if (UNLIKELY(!decoder.TrySkipPackedIntRuntime(cursor))) {
      return false;
    }

    // Then decode the non tombstone properties.
    bool any_property_failed = false;
    ForEachPresentProperty([&](auto property, std::size_t) constexpr {
      if (UNLIKELY(any_property_failed)) {
        // A previous property failed to decode, so we should stop decoding.
        return;
      }

      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      if (UNLIKELY((!ValueTypeTraits::template Decode<false, false>(decoder, cursor,
                                                                    property.GetValue())))) {
        any_property_failed = true;
      }
    });
    return !any_property_failed;
  }

  static consteval SizeStatus GetFullEncodedSizeStatus() {
    // The full size status just depends on the status of the properties.
    return GetEncodedPropertiesSizeStatus();
  }

  static consteval std::size_t GetFullEncodedSizeAtCompileTime() {
    static_assert(GetFullEncodedSizeStatus() == SizeStatus::KNOWN_AT_COMPILE_TIME);
    std::size_t encoded_size = 0;

    // Add the properties bitset packed size.
    encoded_size +=
        FORCE_COMPILE_TIME_EVAL(PackedInt::NumEncodedBytesForValue(GetPropertiesBitset()));

    // Add the encoded property length size.
    encoded_size += FORCE_COMPILE_TIME_EVAL(
        PackedInt::NumEncodedBytesForValue(GetEncodedPropertiesSizeAtCompileTime()));

    // Add the encoded properties.
    encoded_size += GetEncodedPropertiesSizeAtCompileTime();

    return encoded_size;
  }

  FORCE_INLINE constexpr std::size_t GetFullEncodedSizeUpFront() {
    static_assert(GetFullEncodedSizeStatus() == SizeStatus::KNOWN_UP_FRONT);
    std::size_t encoded_size = 0;

    // Add the properties bitset packed size.
    encoded_size +=
        FORCE_COMPILE_TIME_EVAL(PackedInt::NumEncodedBytesForValue(GetPropertiesBitset()));

    // Add the encoded property length size.
    std::size_t encoded_properties_size = GetEncodedPropertiesSizeUpFront();
    encoded_size += PackedInt::NumEncodedBytesForValue(encoded_properties_size);

    // Add the encoded properties.
    encoded_size += encoded_properties_size;

    return encoded_size;
  }

  static consteval SizeStatus GetEncodedPropertiesSizeStatus() {
    // The size status of the encoded properties is the "weakest" (i.e maximum) of all of the
    // properties themselves.
    SizeStatus weakest_status = SizeStatus::KNOWN_AT_COMPILE_TIME;
    ForEachPropertyType([&](auto property, std::size_t) constexpr {
      if (property.kIsTombstone) {
        // Tombstones are not encoded.
        return;
      }

      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      weakest_status = std::max(weakest_status, ValueTypeTraits::kEncodedSizeStatus);
    });
    return weakest_status;
  }

private:
  using PropertiesBitset = std::uint64_t;
  PropertiesTuple properties_tuple;

  template <typename StructType>
  NO_INLINE bool DecodeSlowPath(StructType& struct_being_decoded, WireDecoder decoder,
                                WireDecoderCursor& cursor) {
    // This struct was encoded with different present properties to the ones we locally have. Decode
    // the properties bitset that was encoded.
    PropertiesBitset encoded_properties_bitset;
    if (!decoder.ReadPackedInt(cursor, encoded_properties_bitset)) {
      return false;
    }

    // We should then decode the encoded length of this struct. We can use this to skip to the end,
    // even if we are locally missing some of the properties that were encoded.
    std::uint64_t encoded_length;
    if (!decoder.ReadPackedInt(cursor, encoded_length)) {
      return false;
    }

    // We should then default initialise the struct which is being decoded. This is because the
    // encoded struct may be missing properties that are locally present, and so we should leave
    // these as the struct's default values.
    struct_being_decoded = StructType();

    // In the slow path, we may end up decoding a tombstoned property, which would take us past the
    // local compile time size, if that is available (as the size status is only based on present
    // properties).
    constexpr bool kDecodingCanAssumeEnoughBytes = false;

    if (!decoder.HasEnoughBytes<kDecodingCanAssumeEnoughBytes>(cursor, encoded_length)) {
      // We do not have enough data for the entire struct.
      return false;
    }

    // Iterate through all of the properties that we have locally.
    std::uint64_t decoder_index_before_decoding = decoder.BytesRead(cursor);
    bool any_property_failed = false;
    ForEachProperty([&](auto property, std::size_t property_index) constexpr {
      if (any_property_failed) {
        // A previous property failed to decode, so we should stop decoding.
        return;
      }

      // See if this property was encoded.
      bool property_was_encoded = ((encoded_properties_bitset >> property_index) & 0b1) != 0;
      if (!property_was_encoded) {
        // This property was either a tombstone or was added after this struct was encoded.
        // Either way it was not encoded.
        return;
      }

      // This property was encoded. Decode it.
      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      if constexpr (property.kIsTombstone) {
        // This property was encoded, but is locally a tombstone. Skip the property.
        if (!ValueTypeTraits::template Skip<kDecodingCanAssumeEnoughBytes>(decoder, cursor)) {
          any_property_failed = true;
        }
      } else {
        // This property was encoded, and it is also present locally. Decode the value.
        if (!ValueTypeTraits::template Decode<kDecodingCanAssumeEnoughBytes, false>(
                decoder, cursor, property.GetValue())) {
          any_property_failed = true;
        }
      }
    });
    if (any_property_failed) {
      return false;
    }

    // We have finished decoding all of the properties that we locally have. Skip to the end of the
    // encoded stream.
    std::uint64_t target_decoder_end_position = decoder_index_before_decoding + encoded_length;
    if (decoder.BytesRead(cursor) > target_decoder_end_position) {
      // This struct decoded further than it said it would. Fail the decoding.
      return false;
    }

    // We have already checked we have enough data in the decoder to skip to the end. Do this.
    decoder.SkipToByteIndex(cursor, target_decoder_end_position);
    return true;
  }

  // This is a bitset with all non-tombstoned property indices set.
  static consteval PropertiesBitset GetPropertiesBitset() {
    // Start with no properties set.
    PropertiesBitset bitset = 0;

    ForEachPropertyType([&](auto property, std::size_t property_index) constexpr {
      if (property.kIsTombstone) {
        // Leave tombstoned properties as zero in the bitset.
      } else {
        // Mark that this property index is not tombstoned.
        bitset |= (1ull << property_index);
      }
    });

    return bitset;
  }

  template <typename Func>
  static consteval void ForEachPropertyType(Func&& func) {
    std::size_t next_property_index = 0;
    std::apply(
        [&](auto... properties) constexpr {
          (([&](auto property) constexpr {
             // Call the callback.
             func(property, next_property_index);
             next_property_index++;
           }(properties)),
           ...);
        },
        PropertiesTypeTuple{});
  }

  static consteval std::size_t GetEncodedPropertiesSizeAtCompileTime() {
    static_assert(GetEncodedPropertiesSizeStatus() == SizeStatus::KNOWN_AT_COMPILE_TIME);

    std::size_t encoded_size = 0;
    ForEachPropertyType([&](auto property, std::size_t) constexpr {
      if constexpr (property.kIsTombstone) {
        // Tombstones are not encoded.
        return;
      } else {
        using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
        if constexpr (ValueTypeTraits::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
          encoded_size += ValueTypeTraits::kCompileTimeEncodedSize;
        }
      }
    });
    return encoded_size;
  }

  FORCE_INLINE constexpr std::size_t GetEncodedPropertiesSizeUpFront() {
    static_assert(GetEncodedPropertiesSizeStatus() == SizeStatus::KNOWN_UP_FRONT);

    std::size_t encoded_size = 0;
    ForEachPresentProperty([&](auto property, std::size_t) constexpr {
      using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
      if constexpr (ValueTypeTraits::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
        encoded_size += ValueTypeTraits::kCompileTimeEncodedSize;
      } else if constexpr (ValueTypeTraits::kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT) {
        encoded_size += ValueTypeTraits::GetUpFrontEncodedSize(property.GetValue());
      }
    });
    return encoded_size;
  }

  static consteval bool AreWeGuaranteedToDecodeCompileTimeSizeProperties() {
    if constexpr (GetFullEncodedSizeStatus() != SizeStatus::KNOWN_AT_COMPILE_TIME) {
      // We don't know the size at compile time, so we are not guaranteed how many bytes we will
      // decode.
      return false;
    }

    // We are guaranteed to decode the compile time size if that is the case for every property.
    bool guaranteed_to_decode_compile_time_size = true;
    ForEachPropertyType([&](auto property, std::size_t) constexpr {
      if constexpr (property.kIsTombstone) {
        // Tombstones are not encoded.
        return;
      } else {
        using ValueTypeTraits = typename decltype(property)::ValueTypeTraits;
        if constexpr (ValueTypeTraits::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
          if constexpr (!ValueTypeTraits::kGuaranteedToDecodeCompileTimeSize) {
            guaranteed_to_decode_compile_time_size = false;
          }
        }
      }
    });
    return guaranteed_to_decode_compile_time_size;
  }

  template <typename Func>
  FLATTEN FORCE_INLINE void ForEachProperty(Func&& func) {
    std::size_t property_index = 0;
    ForEachTupleElement(properties_tuple, [&](auto property) {
      func(property, property_index);
      property_index++;
    });
  }

  template <typename Func>
  FLATTEN FORCE_INLINE void ForEachPresentProperty(Func&& func) {
    ForEachProperty([&](auto property, std::size_t property_index) FORCE_INLINE_LAMBDA {
      if constexpr (!property.kIsTombstone) {
        func(property, property_index);
      }
    });
  }

  template <typename F>
  FORCE_INLINE static void ForEachBitInBitset(std::uint64_t bitset, F&& functor) {
    static_assert(std::is_invocable_r_v<void, F, std::size_t>);
    while (bitset != 0) {
      uint64_t t = KeepLeastSignificantBit(bitset);
      auto trailing_zeroes = NumTrailingZeros(bitset);
      std::size_t index = trailing_zeroes;
      functor(index);
      bitset ^= t;
    }
  }
};

// This will skip a property set in a decoder, and does not depend on the struct type itself.
inline bool SkipPropertySet(WireDecoder decoder, WireDecoderCursor& cursor) {
  // All structs are encoded as a packed properties bitset, then a packed encoded properties
  // length, then the properties.
  //
  // We can just skip to the encoded properties length, then use that to skip all of the
  // properties.
  //
  // First skip the properties bitset.
  if (!decoder.TrySkipPackedIntRuntime(cursor)) {
    return false;
  }

  // Then read the encoded properties length.
  std::uint64_t encoded_properties_length;
  if (!decoder.ReadPackedInt(cursor, encoded_properties_length)) {
    return false;
  }

  // Then skip the encoded properties.
  return decoder.SkipBytes<false>(cursor, encoded_properties_length);
}

// We encode the payload value of a tagged variant as a PropertySet containing a single pointer to
// an element. This is so that we can skip the value (by skipping a `smash::TombstonedStruct`) if we
// are locally missing this variant tag.
template <typename T>
struct SingleValuePropertySet {
  const T* value = nullptr;

  auto CollectProperties() const {
    return PropertySet{std::make_tuple(PresentProperty<T>(*value))};
  }
};

}  // namespace detail

}  // namespace somnia::smash