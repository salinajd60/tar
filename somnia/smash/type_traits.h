#pragma once

#include "somnia/lib/address.h"
#include "somnia/lib/bitset.h"
#include "somnia/lib/common.h"
#include "somnia/lib/traits.h"
#include "wire_encoding.h"
#include <type_traits>

namespace somnia::smash {

// This is a specific empty type to represent "some struct". It can be used in a tombstone, when the
// struct that is tombstoned has been deleted from the codebase.
//
// The type trait for this struct does not implement encoding or decoding, this type can only be
// skipped.
struct TombstonedStruct {};

namespace detail {

// Each "size" in Smash has a particular status, which is based on what type it is representing.
// These statuses don't impact the encoded format, but do impact the encoding and decoding code,
// specifically to optimise for the cases where we know more about the encoded size of a type.
enum class SizeStatus {
  // This size is known at compile time, and can be used in constant expressions. This is the
  // "strongest" type of size. Examples are integers, hashes, structs made only of compile time
  // known sized types, etc.
  KNOWN_AT_COMPILE_TIME = 0,

  // This size is not known at compile time, but we can trivially, in O(1) time, calculate it at
  // runtime, before we actually encode the type. An example is a string, where we know the encoded
  // size from the size of the string. Another example is a vector of a `KNOWN_AT_COMPILE_TIME`
  // sized type, as we can do the vector size * the compile time size of the inner type.
  KNOWN_UP_FRONT = 1,

  // For this size, we need to actually encode the type to figure out the size. This is the
  // "weakest" type of size. An example is a vector of strings.
  NOT_KNOWN = 2
};

// These are compile time properties used during encoding.
struct EncodingTraits {
  // If true, the encoding code can assume that the encoder has enough space for the type (and does
  // not need to check).
  bool kAssumeEncoderCapacity = false;

  constexpr static EncodingTraits Default() {
    return {};
  }

  constexpr EncodingTraits AssumingEncoderCapacity() const {
    EncodingTraits traits = *this;
    traits.kAssumeEncoderCapacity = true;
    return traits;
  }

private:
  EncodingTraits() = default;
};

// This is where we define the different supported types in Smash. To add a new type you need to add
// a new specialisation of `SmashTypeTrait`.
template <typename T, typename = void>
struct SmashTypeTrait {
  // Require a template specialisation to use.
  static constexpr bool kIsDefined = false;

  // Each implemented type has a "status" of its encoded size, depending on the type. This is used
  // to generate optimised assembly for types where we know more information about their size. See
  // `SizeStatus`.
  static constexpr SizeStatus NotImplemented_kEncodedSizeStatus{};

  // If `kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME`, this must be defined, and is set
  // to the encoded size in bytes of this type.
  static constexpr std::size_t NotImplemented_kCompileTimeEncodedSize{};

  // If `kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME`, this must be defined, and is true
  // iff the encoded format matches exactly what the memory layout of the type is. This is true for
  // integral types, or fixed arrays of integral types, for example.
  static constexpr bool NotImplemented_kEncodedFormatMatchesMemoryLayout{};

  // If true, every value of this type is guaranteed to encode to the same serialised version, and
  // there does not exist two different byte strings which decode to the same valid value. For
  // example, this is not the case for the encoding of an unordered map, or for a property set (as
  // properties can be added and removed), or any type containing those types.
  static constexpr bool NotImplemented_kIsCanonical{};

  // If `kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT`, this must be implemented, and it gets
  // the encoded size from the value.
  static constexpr std::size_t NotImplemented_GetUpFrontEncodedSize(const T& value) {
    return 0;
  }

  // This must be implemented for all types. It should encode the type into the WireEncoder. The
  // template defines if the implementation can assume there is enough bytes in the encoder (as the
  // caller has checked this already).
  template <typename Encoder, EncodingTraits kTraits>
  static void NotImplemented_Encode(Encoder& encoder, WireEncoderCursor& cursor, const T& value) {}

  // This must be implemented for all types. It should decode the type from a WireDecoder. The
  // template defines if the implementation can assume there is enough bytes remaining in the
  // decoder (as the caller has checked this already).
  //
  // This should return if the type was successfully decoded.
  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  static bool NotImplemented_Decode(WireDecoder decoder, WireDecoderCursor& cursor, T& value) {
    return false;
  }

  // This must be implemented for all types. It should skip the type in a WireDecoder. The
  // template defines if the implementation can assume there is enough bytes remaining in the
  // decoder (as the caller has checked this already).
  //
  // This should return if the type was successfully skipped.
  template <bool AssumeEnoughBytes>
  static bool NotImplemented_Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    return false;
  }
};

// Type trait to see if the CollectProperties method exists on a type.
template <typename, typename = void>
struct HasCollectProperties : std::false_type {};
template <typename T>
struct HasCollectProperties<T, std::void_t<decltype(&T::CollectProperties)>> : std::true_type {};

// Type trait to see if the GetSmashPropertySetPrefixSizeForPrefixVersion method exists on a type,
// as well as its parameter version type.
template <typename, typename = void>
struct HasGetSmashPropertySetPrefixSizeForPrefixVersion : std::false_type {};
template <typename T>
struct HasGetSmashPropertySetPrefixSizeForPrefixVersion<
    T, std::void_t<decltype(&T::GetSmashPropertySetPrefixSizeForPrefixVersion)>> : std::true_type {
  // Get the version enum type by checking the first argument of
  // `GetSmashPropertySetPrefixSizeForPrefixVersion`.
  using VersionType = std::tuple_element_t<
      0, traits::ArgumentsTuple<decltype(&T::GetSmashPropertySetPrefixSizeForPrefixVersion)>>;

  // This must be an enum.
  static_assert(std::is_enum_v<VersionType>,
                "GetSmashPropertySetPrefixSizeForPrefixVersion must take a single enum class "
                "version parameter.");
};

// Type trait to see if a SmashVersion enum exists on a type, which should match the parameter type
// of GetSmashPropertySetPrefixSizeForPrefixVersion (which must be implemented).
// TODO: It might be simpler to merge these requirements
template <typename, typename = void>
struct HasSmashPrefixVersionEnum : std::false_type {};
template <typename T>
struct HasSmashPrefixVersionEnum<T, std::void_t<typename T::SmashVersion>> : std::true_type {
  // This must define `GetSmashPropertySetPrefixSizeForPrefixVersion`.
  static_assert(HasGetSmashPropertySetPrefixSizeForPrefixVersion<T>::value);

  static_assert(
      std::is_same_v<typename HasGetSmashPropertySetPrefixSizeForPrefixVersion<T>::VersionType,
                     typename T::SmashVersion>);
};

// Type trait to see if the CollectFixedProperties method exists on a type.
template <typename, typename = void>
struct HasCollectFixedProperties : std::false_type {};
template <typename T>
struct HasCollectFixedProperties<T, std::void_t<decltype(&T::CollectFixedProperties)>>
: std::true_type {};

// Type trait to see if the PostSmashDeserialise method exists on a type.
template <typename, typename = void>
struct HasPostSmashDeserialise : std::false_type {};
template <typename T>
struct HasPostSmashDeserialise<T, std::void_t<decltype(&T::PostSmashDeserialise)>>
: std::true_type {};

// This is implemented in property.h
inline bool SkipPropertySet(WireDecoder decoder, WireDecoderCursor& cursor);

template <typename T>
struct SingleValuePropertySet;

// Structs that implement CollectProperties.
template <typename T>
struct SmashTypeTrait<T, std::enable_if_t<HasCollectProperties<T>::value>> {
  using PropertySet = std::invoke_result_t<decltype(&T::CollectProperties), const T&>;
  static constexpr bool kIsDefined = true;

  // Property sets are not canonical, as they can have properties added or removed, and the packed
  // integers themselves are not canonical.
  static constexpr bool kIsCanonical = false;

  // See if this property set is "versioned".
  static constexpr bool kIsPrefixVersionedPropertySet =
      HasGetSmashPropertySetPrefixSizeForPrefixVersion<T>::value;

  // We look up the encoded size status from the property set which this struct returns, unless this
  // is a versioned property set, in which case the encoded size is unknown (as we do not know the
  // version).
  static constexpr SizeStatus kEncodedSizeStatus = []() {
    if constexpr (kIsPrefixVersionedPropertySet) {
      return SizeStatus::NOT_KNOWN;
    } else {
      return PropertySet::GetFullEncodedSizeStatus();
    }
  }();
  static constexpr std::size_t kCompileTimeEncodedSize = []() constexpr {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME);
    static_assert(!kIsPrefixVersionedPropertySet);
    return PropertySet::GetFullEncodedSizeAtCompileTime();
  }();

  // User structs have extra headers in the encoded format.
  static constexpr bool kEncodedFormatMatchesMemoryLayout = false;

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const T& value) {
    // Collect the property set.
    auto property_set = value.CollectProperties();

    // And return the encoded size from that.
    return property_set.GetFullEncodedSizeUpFront();
  }

  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                          const T& value) {
    // Get the property set from the value.
    auto property_set = value.CollectProperties();

    if constexpr (kIsPrefixVersionedPropertySet) {
      // This is a prefix versioned property set, find the version enum type for this struct.
      using VersionType = typename HasGetSmashPropertySetPrefixSizeForPrefixVersion<T>::VersionType;

      // This must have been passed in to the encode as an element of `PrefixVersionsTuple`.
      static_assert(
          traits::TupleHasType<VersionType,
                               typename decltype(encoder.storage)::PrefixVersionsTuple>::value,
          "Versioned encode missing property set version type");

      // Load the version instance of this version type.
      VersionType encoded_version = std::get<VersionType>(encoder.storage.user_versions_tuple);

      // Then generate assembly for each unique version, to encode that property set.
      EnumSwitch<VersionType>(encoded_version, [&](auto version) {
        // Get the number of properties for this version. This works because `version` is a
        // constexpr.
        constexpr std::uint64_t num_properties =
            T::GetSmashPropertySetPrefixSizeForPrefixVersion(version);

        // Then build a property set with only this number of properties.
        auto prefixed_property_set = property_set.template PrefixedPropertySet<num_properties>();

        // And encode using this property set.
        prefixed_property_set.template Encode<Encoder, kTraits>(encoder, cursor);
      });
    } else {
      // This is a non-versioned property set. Use the default property set.
      property_set.template Encode<Encoder, kTraits>(encoder, cursor);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FLATTEN FORCE_INLINE static bool Decode(WireDecoder decoder, WireDecoderCursor& cursor,
                                          T& value) {
    // Get the property set from the value.
    auto property_set = value.CollectProperties();

    // Decode the property set.
    bool result =
        property_set.template Decode<AssumeCompileTimeSizeSpace, MustDecodeCompileTimeSize, T>(
            value, decoder, cursor);

    // Call PostSmashDeserialise, if it exists on the type. This is called regardless of the
    // deserialisation result.
    if constexpr (HasPostSmashDeserialise<T>::value) {
      value.PostSmashDeserialise();
    }

    return result;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    // This struct was encoded as a property set. Skip that.
    return SkipPropertySet(decoder, cursor);
  }
};

template <>
struct SmashTypeTrait<TombstonedStruct> {
  static constexpr bool kIsDefined = true;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::NOT_KNOWN;
  static constexpr bool kIsCanonical = false;

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    // This struct was encoded as a property set. Skip that.
    return SkipPropertySet(decoder, cursor);
  }
};

// Integrals.
template <typename T>
struct SmashTypeTrait<T, std::enable_if_t<traits::IsIntegral<T> && !std::is_same_v<bool, T>>> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = true;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_AT_COMPILE_TIME;
  static constexpr std::size_t kCompileTimeEncodedSize = sizeof(T);
  static_assert(sizeof(std::size_t) == 8, "This must use consistent sizes for variable size types");
  static constexpr bool kEncodedFormatMatchesMemoryLayout = true;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor, const T& value) {
    encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(cursor, &value, sizeof(T));
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder decoder, WireDecoderCursor& cursor, T& value) {
    if (!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(cursor, sizeof(T))) {
      return false;
    }

    std::memcpy(&value, decoder.ReadBytes(cursor, sizeof(T)), sizeof(T));
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    return decoder.SkipBytes<AssumeEnoughBytes>(cursor, kCompileTimeEncodedSize);
  }
};

// Booleans.
template <>
struct SmashTypeTrait<bool> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = true;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_AT_COMPILE_TIME;
  static constexpr std::size_t kCompileTimeEncodedSize = 1;
  static_assert(sizeof(bool) == 1);
  // The encoder forces a 0 or a 1 so it doesn't necessarily match the in-memory layout.
  static constexpr bool kEncodedFormatMatchesMemoryLayout = false;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor, const bool& value) {
    // Write the boolean as a single byte. We force it to be a 0 or a 1 here despite it being UB
    // otherwise.
    bool boolean_value = value ? 1 : 0;
    encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(cursor, &boolean_value, 1);
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder decoder, WireDecoderCursor& cursor, bool& value) {
    if (!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(cursor, 1)) {
      return false;
    }

    // Load the value as a std::uint8_t.
    std::uint8_t int_value;
    std::memcpy(&int_value, decoder.ReadBytes(cursor, 1), 1);

    // And make sure it is 0 or 1.
    if (UNLIKELY(int_value >= 2)) {
      return false;
    }

    // Then set the boolean.
    value = int_value != 0;
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    return decoder.SkipBytes<AssumeEnoughBytes>(cursor, kCompileTimeEncodedSize);
  }
};

// Floats.
template <typename T>
struct SmashTypeTrait<T, std::enable_if_t<traits::IsFloatingPoint<T>>> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = false;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_AT_COMPILE_TIME;
  static constexpr std::size_t kCompileTimeEncodedSize = sizeof(T);
  static constexpr bool kEncodedFormatMatchesMemoryLayout = true;

  // Smash uses IEEE-754 floating points.
  static_assert(std::numeric_limits<T>::is_iec559);

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor, const T& value) {
    encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(cursor, &value, sizeof(T));
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder decoder, WireDecoderCursor& cursor, T& value) {
    if (!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(cursor, sizeof(T))) {
      return false;
    }

    std::memcpy(&value, decoder.ReadBytes(cursor, sizeof(T)), sizeof(T));
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    return decoder.SkipBytes<AssumeEnoughBytes>(cursor, kCompileTimeEncodedSize);
  }
};

// Strings.
template <>
struct SmashTypeTrait<std::string> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = true;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_UP_FRONT;

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const std::string& value) {
    // We encode a length prefix and then the payload data.
    return sizeof(std::uint32_t) + value.size();
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const std::string_view& value) {
    // Encode the length of the string in 4 bytes.
    DEBUG_ASSERT(value.size() <= std::numeric_limits<std::uint32_t>::max());
    SmashTypeTrait<std::uint32_t>::Encode<Encoder, kTraits>(encoder, cursor, value.size());

    // And then the string data itself.
    encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(cursor, value.data(), value.size());
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder decoder, WireDecoderCursor& cursor,
                                  std::string& value) {
    // Decode the 4 byte string length.
    std::uint32_t string_length;
    if (!SmashTypeTrait<std::uint32_t>::Decode<false, false>(decoder, cursor, string_length)) {
      return false;
    }

    // See if we have enough bytes for the string.
    if (!decoder.HasEnoughBytes<false>(cursor, string_length)) {
      return false;
    }

    // Copy out the string data.
    const char* data = reinterpret_cast<const char*>(decoder.ReadBytes(cursor, string_length));
    value.assign(data, string_length);
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    // Decode the 4 byte string length.
    std::uint32_t string_length;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                         string_length)) {
      return false;
    }

    // Then try and skip this many bytes.
    return decoder.SkipBytes<AssumeEnoughBytes>(cursor, string_length);
  }
};

// String views.
template <>
struct SmashTypeTrait<std::string_view> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = true;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_UP_FRONT;

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const std::string_view& value) {
    // We encode a length prefix and then the payload data.
    return sizeof(std::uint32_t) + value.size();
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const std::string_view& value) {
    // Encode the length of the string in 4 bytes.
    SmashTypeTrait<std::uint32_t>::Encode<Encoder, kTraits>(encoder, cursor, value.size());

    // And then the string data itself.
    encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(cursor, value.data(), value.size());
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  std::string_view& value) {
    // Note that the output string_view is only valid within the lifetime of the buffer pointed to
    // by `WireDecoder`. If that is not guaranteed to outlive the output string_view, consider
    // decoding the value as a string type instead as these are encoded equivalently.

    // Decode the 4 byte string length.
    std::uint32_t string_length;
    if (!SmashTypeTrait<std::uint32_t>::Decode<false, false>(decoder, cursor, string_length)) {
      return false;
    }

    // See if we have enough bytes for the string.
    if (!decoder.HasEnoughBytes<false>(cursor, string_length)) {
      return false;
    }

    // Then assign the string view to this data span.
    const char* data = reinterpret_cast<const char*>(decoder.ReadBytes(cursor, string_length));
    value = std::string_view(data, string_length);
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder decoder, WireDecoderCursor& cursor) {
    // Decode the 4 byte string length.
    std::uint32_t string_length;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                         string_length)) {
      return false;
    }

    // Then try and skip this many bytes.
    return decoder.SkipBytes<AssumeEnoughBytes>(cursor, string_length);
  }
};

// Optionals.
template <typename T>
  requires SmashTypeTrait<T>::kIsDefined
struct SmashTypeTrait<Optional<T>> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = SmashTypeTrait<T>::kIsCanonical;

  static constexpr SizeStatus kEncodedSizeStatus = []() {
    if constexpr (SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME ||
                  SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT) {
      // We don't know the encoded size of an optional at compile time, but if we know the inner
      // type up front we can calculate the optional encoded size up front too.
      return SizeStatus::KNOWN_UP_FRONT;
    } else {
      return SizeStatus::NOT_KNOWN;
    }
  }();

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const Optional<T>& value) {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT);
    // We encode a single marker byte to determine if the optional is full, and then potentially the
    // value itself.
    if (value) {
      if constexpr (SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
        return 1 + SmashTypeTrait<T>::kCompileTimeEncodedSize;
      } else {
        return 1 + SmashTypeTrait<T>::GetUpFrontEncodedSize(*value);
      }
    } else {
      return 1;
    }
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const Optional<T>& value) {
    // Encode a byte to determine if the optional is full.
    SmashTypeTrait<std::uint8_t>::Encode<Encoder, kTraits>(encoder, cursor, value ? 1 : 0);

    // And then encode the inner value, if it is present.
    if (value) {
      SmashTypeTrait<T>::template Encode<Encoder, kTraits>(encoder, cursor, *value);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  Optional<T>& value) {
    // Decode the marker byte.
    std::uint8_t has_value;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeCompileTimeSizeSpace,
                                              MustDecodeCompileTimeSize>(decoder, cursor,
                                                                         has_value)) {
      return false;
    }

    if (has_value == 0) {
      // This is an empty optional.
      value.reset();
      return true;
    } else if (has_value == 1) {
      // This is a full optional.
      value.emplace();
      return SmashTypeTrait<T>::template Decode<AssumeCompileTimeSizeSpace,
                                                MustDecodeCompileTimeSize>(decoder, cursor, *value);
    } else {
      // This is an invalid optional.
      return false;
    }
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Decode the marker byte.
    std::uint8_t has_value;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                        has_value)) {
      return false;
    }

    if (has_value == 0) {
      // This is an empty optional.
      return true;
    } else if (has_value == 1) {
      // This is a full optional. Skip the inner type.
      return SmashTypeTrait<T>::template Skip<AssumeEnoughBytes>(decoder, cursor);
    } else {
      // This is an invalid optional.
      return false;
    }
  }
};

// Heap optionals.
template <typename T>
  requires SmashTypeTrait<T>::kIsDefined
struct SmashTypeTrait<HeapOptional<T>> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = SmashTypeTrait<T>::kIsCanonical;

  static constexpr SizeStatus kEncodedSizeStatus = []() {
    if constexpr (SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME ||
                  SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT) {
      // We don't know the encoded size of an optional at compile time, but if we know the inner
      // type up front we can calculate the optional encoded size up front too.
      return SizeStatus::KNOWN_UP_FRONT;
    } else {
      return SizeStatus::NOT_KNOWN;
    }
  }();

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const HeapOptional<T>& value) {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT);
    // We encode a single marker byte to determine if the optional is full, and then potentially the
    // value itself.
    if (value) {
      if constexpr (SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
        return 1 + SmashTypeTrait<T>::kCompileTimeEncodedSize;
      } else {
        return 1 + SmashTypeTrait<T>::GetUpFrontEncodedSize(*value);
      }
    } else {
      return 1;
    }
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const HeapOptional<T>& value) {
    // Encode a byte to determine if the optional is full.
    SmashTypeTrait<std::uint8_t>::Encode<Encoder, kTraits>(encoder, cursor, value ? 1 : 0);

    // And then encode the inner value, if it is present.
    if (value) {
      SmashTypeTrait<T>::template Encode<Encoder, kTraits>(encoder, cursor, *value);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  HeapOptional<T>& value) {
    // Decode the marker byte.
    std::uint8_t has_value;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeCompileTimeSizeSpace,
                                              MustDecodeCompileTimeSize>(decoder, cursor,
                                                                         has_value)) {
      return false;
    }

    if (has_value == 0) {
      // This is an empty optional.
      value.reset();
      return true;
    } else if (has_value == 1) {
      // This is a full optional.
      value.emplace();
      return SmashTypeTrait<T>::template Decode<AssumeCompileTimeSizeSpace,
                                                MustDecodeCompileTimeSize>(decoder, cursor, *value);
    } else {
      // This is an invalid optional.
      return false;
    }
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Decode the marker byte.
    std::uint8_t has_value;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                        has_value)) {
      return false;
    }

    if (has_value == 0) {
      // This is an empty optional.
      return true;
    } else if (has_value == 1) {
      // This is a full optional. Skip the inner type.
      return SmashTypeTrait<T>::template Skip<AssumeEnoughBytes>(decoder, cursor);
    } else {
      // This is an invalid optional.
      return false;
    }
  }
};

// Unique pointers. This is encoded equivalently to an Optional<T>.
template <typename T>
  requires SmashTypeTrait<T>::kIsDefined
struct SmashTypeTrait<std::unique_ptr<T>> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = SmashTypeTrait<T>::kIsCanonical;

  static constexpr SizeStatus kEncodedSizeStatus = []() {
    if constexpr (SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME ||
                  SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT) {
      // We don't know the encoded size of a unique pointer at compile time, but if we know the
      // inner type up front we can calculate the unique pointer encoded size up front too.
      return SizeStatus::KNOWN_UP_FRONT;
    } else {
      return SizeStatus::NOT_KNOWN;
    }
  }();

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const std::unique_ptr<T>& value) {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT);
    // We encode a single marker byte to determine if the pointer is full, and then potentially the
    // value itself.
    if (value) {
      if constexpr (SmashTypeTrait<T>::kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
        return 1 + SmashTypeTrait<T>::kCompileTimeEncodedSize;
      } else {
        return 1 + SmashTypeTrait<T>::GetUpFrontEncodedSize(*value);
      }
    } else {
      return 1;
    }
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const std::unique_ptr<T>& value) {
    // Encode a byte to determine if the pointer is full.
    SmashTypeTrait<std::uint8_t>::Encode<Encoder, kTraits>(encoder, cursor, value ? 1 : 0);

    // And then encode the inner value, if it is present.
    if (value) {
      SmashTypeTrait<T>::template Encode<Encoder, kTraits>(encoder, cursor, *value);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  std::unique_ptr<T>& value) {
    // Decode the marker byte.
    std::uint8_t has_value;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeCompileTimeSizeSpace,
                                              MustDecodeCompileTimeSize>(decoder, cursor,
                                                                         has_value)) {
      return false;
    }

    if (has_value == 0) {
      // This is an empty pointer.
      value.reset();
      return true;
    } else if (has_value == 1) {
      // This is a full pointer.
      value = std::make_unique<T>();
      return SmashTypeTrait<T>::template Decode<AssumeCompileTimeSizeSpace,
                                                MustDecodeCompileTimeSize>(decoder, cursor, *value);
    } else {
      // This is an invalid optional.
      return false;
    }
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Decode the marker byte.
    std::uint8_t has_value;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                        has_value)) {
      return false;
    }

    if (has_value == 0) {
      // This is an empty pointer.
      return true;
    } else if (has_value == 1) {
      // This is a full pointer. Skip the inner type.
      return SmashTypeTrait<T>::template Skip<AssumeEnoughBytes>(decoder, cursor);
    } else {
      // This is an invalid optional.
      return false;
    }
  }
};

// Tuples (including pairs).
template <typename... Elements>
struct SmashTypeTrait<std::tuple<Elements...>> {
  static constexpr bool kIsDefined = true;

  static constexpr bool kIsCanonical = []() {
    // Tuples are canonical if all of their elements are canonical.
    bool format_will_never_change = true;
    ((format_will_never_change =
          format_will_never_change && SmashTypeTrait<std::decay_t<Elements>>::kIsCanonical),
     ...);
    return format_will_never_change;
  }();

  static constexpr SizeStatus kEncodedSizeStatus = []() {
    // The encoded size status is the maximum status of all elements (i.e. the weakest).
    SizeStatus weakest_status = SizeStatus::KNOWN_AT_COMPILE_TIME;
    ((weakest_status =
          std::max(weakest_status, SmashTypeTrait<std::decay_t<Elements>>::kEncodedSizeStatus)),
     ...);
    return weakest_status;
  }();

  static constexpr std::size_t kCompileTimeEncodedSize = []() constexpr {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME);
    // This is the sum of all element's sizes.
    std::size_t total_size = 0;
    ((total_size += SmashTypeTrait<std::decay_t<Elements>>::kCompileTimeEncodedSize), ...);
    return total_size;
  }();

  static constexpr std::size_t kEncodedFormatMatchesMemoryLayout = []() constexpr {
    if constexpr (!kCompileTimeEncodedSize) {
      // This cannot be true for non compile time known tuples.
      return false;
    }

    // This is true if it is true for all elements, and the compile time size matches the size of
    // the tuple (i.e. there are no padding bytes).
    bool true_for_tuple = kCompileTimeEncodedSize == sizeof(std::tuple<Elements...>);
    ((true_for_tuple = true_for_tuple &&
          SmashTypeTrait<std::decay_t<Elements>>::kEncodedFormatMatchesMemoryLayout),
     ...);
    return true_for_tuple;
  }();

  FORCE_INLINE static constexpr std::size_t
  GetUpFrontEncodedSize(const std::tuple<Elements...>& value) {
    // The size is the sum of all elements.
    std::size_t total_size = 0;
    ForEachTupleElement(value, [&](const auto& element) {
      using Element = std::decay_t<decltype(element)>;
      if constexpr (SmashTypeTrait<Element>::kEncodedSizeStatus ==
                    SizeStatus::KNOWN_AT_COMPILE_TIME) {
        total_size += SmashTypeTrait<Element>::kCompileTimeEncodedSize;
      } else {
        total_size += SmashTypeTrait<Element>::GetUpFrontEncodedSize(element);
      }
    });
    return total_size;
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const std::tuple<Elements...>& value) {
    // Encode each element.
    ForEachTupleElement(value, [&](const auto& element) {
      using Element = std::decay_t<decltype(element)>;
      SmashTypeTrait<Element>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    });
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  std::tuple<Elements...>& value) {
    // Decode each element.
    bool any_element_failed = false;
    ForEachTupleElement(value, [&](auto& element) {
      using Element = std::decay_t<decltype(element)>;

      if (any_element_failed) {
        // A previous element failed. Don't decode further.
        return;
      }

      if (!SmashTypeTrait<Element>::template Decode<AssumeCompileTimeSizeSpace,
                                                    MustDecodeCompileTimeSize>(decoder, cursor,
                                                                               element)) {
        any_element_failed = true;
      }
    });
    return !any_element_failed;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Skip each element.
    bool any_element_failed = false;
    (([&](auto element) {
       if (any_element_failed) {
         // A previous element failed. Don't skip further.
         return;
       }

       if (!SmashTypeTrait<decltype(element)>::template Skip<AssumeEnoughBytes>(decoder, cursor)) {
         any_element_failed = true;
       }
     }(Elements{})),
     ...);
    return !any_element_failed;
  }
};

// Pairs are just a special case of the tuple.
template <typename First, typename Second>
  requires SmashTypeTrait<First>::kIsDefined && SmashTypeTrait<Second>::kIsDefined
struct SmashTypeTrait<std::pair<First, Second>> : SmashTypeTrait<std::tuple<First, Second>> {
  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const std::pair<First, Second>& value) {
    // Encode each element.
    SmashTypeTrait<First>::template Encode<Encoder, kTraits>(encoder, cursor, value.first);
    SmashTypeTrait<Second>::template Encode<Encoder, kTraits>(encoder, cursor, value.second);
  }

  // Add a specialisation for const keys, as these are the pairs used in maps.
  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const std::pair<const First, Second>& value) {
    // Encode each element.
    SmashTypeTrait<First>::template Encode<Encoder, kTraits>(encoder, cursor, value.first);
    SmashTypeTrait<Second>::template Encode<Encoder, kTraits>(encoder, cursor, value.second);
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  std::pair<First, Second>& value) {
    // Decode each element.
    if (!SmashTypeTrait<First>::template Decode<AssumeCompileTimeSizeSpace,
                                                MustDecodeCompileTimeSize>(decoder, cursor,
                                                                           value.first)) {
      return false;
    }
    if (!SmashTypeTrait<Second>::template Decode<AssumeCompileTimeSizeSpace,
                                                 MustDecodeCompileTimeSize>(decoder, cursor,
                                                                            value.second)) {
      return false;
    }
    return true;
  }
};

// Structs that implement CollectFixedProperties. These are encoded and decoded as Smash tuples.
template <typename T>
struct SmashTypeTrait<T, std::enable_if_t<HasCollectFixedProperties<T>::value>>
: SmashTypeTrait<std::invoke_result_t<decltype(&T::CollectFixedProperties), const T&>> {
  using PropertiesTuple = std::invoke_result_t<decltype(&T::CollectFixedProperties), const T&>;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor, const T& value) {
    // Encode the fixed properties tuple.
    auto properties_tuple = value.CollectFixedProperties();
    SmashTypeTrait<PropertiesTuple>::template Encode<Encoder, kTraits>(encoder, cursor,
                                                                       properties_tuple);
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor, T& value) {
    // Decode the fixed properties tuple, as it contains references into `value`.
    auto properties_tuple = value.CollectFixedProperties();
    return SmashTypeTrait<PropertiesTuple>::template Decode<AssumeCompileTimeSizeSpace,
                                                            MustDecodeCompileTimeSize>(
        decoder, cursor, properties_tuple);
  }
};

// Dynamic collections. We provide a base class which is implemented for specific collections below.
template <typename Collection, typename = void>
struct DynamicCollectionTraits {
  using InnerType = typename Collection::not_implemented;
};
template <typename Collection>
struct DynamicCollectionBaseSmashTypeTrait {
  using CollectionTraits = DynamicCollectionTraits<Collection>;
  using InnerType = typename CollectionTraits::InnerType;

  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = CollectionTraits::kIsCanonical;

  static constexpr SizeStatus kEncodedSizeStatus = []() {
    if constexpr (SmashTypeTrait<InnerType>::kEncodedSizeStatus ==
                  SizeStatus::KNOWN_AT_COMPILE_TIME) {
      // We don't know the encoded size of a dynamic collection at compile time, but if we know the
      // inner type at compile time, then we know the encoded size up front (as it is a trivial
      // calculation).
      return SizeStatus::KNOWN_UP_FRONT;
    } else {
      return SizeStatus::NOT_KNOWN;
    }
  }();

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const Collection& value) {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT);
    static_assert(SmashTypeTrait<InnerType>::kEncodedSizeStatus ==
                  SizeStatus::KNOWN_AT_COMPILE_TIME);
    // We encode a 4 byte length, and then it is the compile time length of the inner multiplied by
    // the size.
    DEBUG_ASSERT(value.size() <= std::numeric_limits<std::uint32_t>::max());
    return sizeof(std::uint32_t) +
        value.size() * SmashTypeTrait<InnerType>::kCompileTimeEncodedSize;
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const Collection& value) {
    // Encode the size in four bytes.
    DEBUG_ASSERT(value.size() <= std::numeric_limits<std::uint32_t>::max());
    SmashTypeTrait<std::uint32_t>::Encode<Encoder, kTraits>(encoder, cursor, value.size());

    // And then encode the inner values with the collection trait.
    CollectionTraits::template EncodeElements<Encoder, kTraits>(encoder, cursor, value);
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  Collection& value) {
    // Decode the collection size.
    std::uint32_t collection_size;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeCompileTimeSizeSpace,
                                               MustDecodeCompileTimeSize>(decoder, cursor,
                                                                          collection_size)) {
      return false;
    }

    // Decode each element using the collection traits.
    return CollectionTraits::template DecodeElements<AssumeCompileTimeSizeSpace,
                                                     MustDecodeCompileTimeSize>(
        decoder, cursor, value, collection_size);
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Decode the collection size.
    std::uint32_t collection_size;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                         collection_size)) {
      return false;
    }

    // Skip each element.
    for (std::size_t i = 0; i < collection_size; i++) {
      if (UNLIKELY(!SmashTypeTrait<InnerType>::template Skip<AssumeEnoughBytes>(decoder, cursor))) {
        return false;
      }
    }

    return true;
  }
};

// Vectors.
template <typename Collection>
struct DynamicCollectionTraits<Collection, std::enable_if_t<traits::IsVector<Collection>::value>> {
  using InnerType = typename Collection::value_type;
  static constexpr bool kIsCanonical = SmashTypeTrait<InnerType>::kIsCanonical;

  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE static void EncodeElements(Encoder& encoder, WireEncoderCursor& cursor,
                                                  const Collection& value) {
    if constexpr (SmashTypeTrait<InnerType>::kEncodedSizeStatus ==
                  SizeStatus::KNOWN_AT_COMPILE_TIME) {
      if constexpr (SmashTypeTrait<InnerType>::kEncodedFormatMatchesMemoryLayout) {
        // The inner type of the vector is able to just be memcpy-ed into the encoded layout. Do
        // this instead of encoding each element separately.
        encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(
            cursor, value.data(), value.size() * sizeof(InnerType));
        return;
      }
    }

    // Otherwise encode all the elements in order.
    for (const auto& element : value) {
      SmashTypeTrait<InnerType>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool DecodeElements(WireDecoder& decoder, WireDecoderCursor& cursor,
                                          Collection& value, std::size_t collection_size) {
    if constexpr (SmashTypeTrait<InnerType>::kEncodedSizeStatus ==
                  SizeStatus::KNOWN_AT_COMPILE_TIME) {
      if constexpr (SmashTypeTrait<InnerType>::kEncodedFormatMatchesMemoryLayout) {
        // The inner type of the vector is able to just be memcpy-ed from the encoded layout. Do
        // this instead of decoding each element separately.
        std::size_t num_bytes = collection_size * sizeof(InnerType);
        if (UNLIKELY(!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(cursor, num_bytes))) {
          // We don't have enough data in the decoder.
          return false;
        }

        value.resize(collection_size);
        PotentiallyZeroMemcpy(value.data(), decoder.ReadBytes(cursor, num_bytes), num_bytes);
        return true;
      }
    }

    // Clear the collection and then decode each element.
    value.clear();
    for (std::size_t i = 0; i < collection_size; i++) {
      InnerType& element = value.emplace_back();
      if (UNLIKELY((!SmashTypeTrait<InnerType>::template Decode<AssumeCompileTimeSizeSpace,
                                                                MustDecodeCompileTimeSize>(
              decoder, cursor, element)))) {
        return false;
      }
    }
    return true;
  }
};
template <typename Collection>
struct SmashTypeTrait<Collection, std::enable_if_t<traits::IsVector<Collection>::value>>
: DynamicCollectionBaseSmashTypeTrait<Collection> {};

// We allow only the encoding of non-byte spans, not the decoding (so they cannot be included in a
// property set that is decoded for example). They are encoded equivalent to a vector.
template <typename Collection>
struct DynamicCollectionTraits<Collection, std::enable_if_t<traits::IsSpan<Collection>::value>> {
  using InnerType = typename Collection::value_type;
  static constexpr bool kIsCanonical = SmashTypeTrait<InnerType>::kIsCanonical;

  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE static void EncodeElements(Encoder& encoder, WireEncoderCursor& cursor,
                                                  const Collection& value) {
    for (const auto& element : value) {
      SmashTypeTrait<InnerType>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    }
  }
};
template <typename T>
struct SmashTypeTrait<Span<const T>> : DynamicCollectionBaseSmashTypeTrait<Span<const T>> {};

// Dynamic slabs.
template <typename Collection>
struct DynamicCollectionTraits<Collection,
                               std::enable_if_t<traits::IsDynamicSlab<Collection>::value>> {
  using InnerType = typename Collection::value_type;
  static constexpr bool kIsCanonical = SmashTypeTrait<InnerType>::kIsCanonical;

  template <typename Encoder, EncodingTraits kTraits>
  FLATTEN FORCE_INLINE static void EncodeElements(Encoder& encoder, WireEncoderCursor& cursor,
                                                  const Collection& value) {
    if constexpr (SmashTypeTrait<InnerType>::kEncodedSizeStatus ==
                  SizeStatus::KNOWN_AT_COMPILE_TIME) {
      if constexpr (SmashTypeTrait<InnerType>::kEncodedFormatMatchesMemoryLayout) {
        // The inner type of the vector is able to just be memcpy-ed into the encoded layout. Do
        // this instead of encoding each element separately.
        encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(
            cursor, value.data(), value.size() * sizeof(InnerType));
        return;
      }
    }

    // Otherwise encode all the elements in order.
    for (const auto& element : value) {
      SmashTypeTrait<InnerType>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool DecodeElements(WireDecoder& decoder, WireDecoderCursor& cursor,
                                          Collection& value, std::size_t collection_size) {
    if constexpr (SmashTypeTrait<InnerType>::kEncodedSizeStatus ==
                  SizeStatus::KNOWN_AT_COMPILE_TIME) {
      if constexpr (SmashTypeTrait<InnerType>::kEncodedFormatMatchesMemoryLayout) {
        // The inner type of the slab is able to just be memcpy-ed from the encoded layout. Do
        // this instead of decoding each element separately.
        std::size_t num_bytes = collection_size * sizeof(InnerType);
        if (UNLIKELY(!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(cursor, num_bytes))) {
          // We don't have enough data in the decoder.
          return false;
        }
        value.resize(MallocDynamicSlabAllocator(), collection_size);
        PotentiallyZeroMemcpy(value.data(), decoder.ReadBytes(cursor, num_bytes), num_bytes);
        return true;
      }
    }

    // Decode each element into a vector first, as we can't incrementally add to a dynamic slab, and
    // we can't pre-allocate the number of elements before we know there is space for them.
    //
    // Note that we could technically make this thread_local and cache the allocation, as Smash will
    // not compile with a recursive type, and we therefore know this templated method cannot
    // recurse into itself with the same type, but this is a difficult implementation detail to
    // guarantee maintenance of and so we conservatively use a fresh allocation each time.
    std::vector<InnerType> decoded_elements;
    for (std::size_t i = 0; i < collection_size; i++) {
      InnerType& element = decoded_elements.emplace_back();
      if (UNLIKELY((!SmashTypeTrait<InnerType>::template Decode<AssumeCompileTimeSizeSpace,
                                                                MustDecodeCompileTimeSize>(
              decoder, cursor, element)))) {
        return false;
      }
    }

    // We could decode all of the elements, assign into the dynamic slab.
    value.assign_move(MallocDynamicSlabAllocator(), decoded_elements);
    return true;
  }
};
template <typename Collection>
struct SmashTypeTrait<Collection, std::enable_if_t<traits::IsDynamicSlab<Collection>::value>>
: DynamicCollectionBaseSmashTypeTrait<Collection> {};

// UnorderedMaps.
template <typename Collection>
struct DynamicCollectionTraits<Collection,
                               std::enable_if_t<traits::IsUnorderedMap<Collection>::value>> {
  using InnerType = std::pair<typename Collection::key_type, typename Collection::mapped_type>;
  // Maps are not canonical as their serialised form can contain duplicates or be out of order.
  static constexpr bool kIsCanonical = false;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void EncodeElements(Encoder& encoder, WireEncoderCursor& cursor,
                                          const Collection& value) {
    for (const auto& element : value) {
      SmashTypeTrait<InnerType>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool DecodeElements(WireDecoder& decoder, WireDecoderCursor& cursor,
                                          Collection& value, std::size_t collection_size) {
    // Clear the collection and then decode each element.
    value.clear();
    for (std::size_t i = 0; i < collection_size; i++) {
      InnerType element;
      if (UNLIKELY((!SmashTypeTrait<InnerType>::template Decode<AssumeCompileTimeSizeSpace,
                                                                MustDecodeCompileTimeSize>(
              decoder, cursor, element)))) {
        return false;
      }
      value.emplace(std::move(element));
    }
    return true;
  }
};
template <typename Collection>
struct SmashTypeTrait<Collection, std::enable_if_t<traits::IsUnorderedMap<Collection>::value>>
: DynamicCollectionBaseSmashTypeTrait<Collection> {};

// OrderedMaps.
template <typename Collection>
struct DynamicCollectionTraits<Collection,
                               std::enable_if_t<traits::IsOrderedMap<Collection>::value>> {
  using InnerType = std::pair<typename Collection::key_type, typename Collection::mapped_type>;
  // Maps are not canonical as their serialised form can contain duplicates or be out of order.
  static constexpr bool kIsCanonical = false;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void EncodeElements(Encoder& encoder, WireEncoderCursor& cursor,
                                          const Collection& value) {
    for (const auto& element : value) {
      SmashTypeTrait<InnerType>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool DecodeElements(WireDecoder& decoder, WireDecoderCursor& cursor,
                                          Collection& value, std::size_t collection_size) {
    // Clear the collection and then decode each element.
    value.clear();
    for (std::size_t i = 0; i < collection_size; i++) {
      InnerType element;
      if (UNLIKELY((!SmashTypeTrait<InnerType>::template Decode<AssumeCompileTimeSizeSpace,
                                                                MustDecodeCompileTimeSize>(
              decoder, cursor, element)))) {
        return false;
      }
      value.emplace(std::move(element));
    }
    return true;
  }
};
template <typename Collection>
struct SmashTypeTrait<Collection, std::enable_if_t<traits::IsOrderedMap<Collection>::value>>
: DynamicCollectionBaseSmashTypeTrait<Collection> {};

// UnorderedSets.
template <typename Collection>
struct DynamicCollectionTraits<Collection,
                               std::enable_if_t<traits::IsUnorderedSet<Collection>::value>> {
  using InnerType = typename Collection::key_type;
  // Maps are not canonical as their serialised form can contain duplicates or be out of order.
  static constexpr bool kIsCanonical = false;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void EncodeElements(Encoder& encoder, WireEncoderCursor& cursor,
                                          const Collection& value) {
    for (const auto& element : value) {
      SmashTypeTrait<InnerType>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool DecodeElements(WireDecoder& decoder, WireDecoderCursor& cursor,
                                          Collection& value, std::size_t collection_size) {
    // Clear the collection and then decode each element.
    value.clear();
    for (std::size_t i = 0; i < collection_size; i++) {
      InnerType element;
      if (UNLIKELY((!SmashTypeTrait<InnerType>::template Decode<AssumeCompileTimeSizeSpace,
                                                                MustDecodeCompileTimeSize>(
              decoder, cursor, element)))) {
        return false;
      }
      value.emplace(std::move(element));
    }
    return true;
  }
};
template <typename Collection>
struct SmashTypeTrait<Collection, std::enable_if_t<traits::IsUnorderedSet<Collection>::value>>
: DynamicCollectionBaseSmashTypeTrait<Collection> {};

// OrderedSets.
template <typename Collection>
struct DynamicCollectionTraits<Collection,
                               std::enable_if_t<traits::IsOrderedSet<Collection>::value>> {
  using InnerType = typename Collection::key_type;
  // Maps are not canonical as their serialised form can contain duplicates or be out of order.
  static constexpr bool kIsCanonical = false;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void EncodeElements(Encoder& encoder, WireEncoderCursor& cursor,
                                          const Collection& value) {
    for (const auto& element : value) {
      SmashTypeTrait<InnerType>::template Encode<Encoder, kTraits>(encoder, cursor, element);
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool DecodeElements(WireDecoder& decoder, WireDecoderCursor& cursor,
                                          Collection& value, std::size_t collection_size) {
    // Clear the collection and then decode each element.
    value.clear();
    for (std::size_t i = 0; i < collection_size; i++) {
      InnerType element;
      if (UNLIKELY((!SmashTypeTrait<InnerType>::template Decode<AssumeCompileTimeSizeSpace,
                                                                MustDecodeCompileTimeSize>(
              decoder, cursor, element)))) {
        return false;
      }
      value.emplace(std::move(element));
    }
    return true;
  }
};
template <typename Collection>
struct SmashTypeTrait<Collection, std::enable_if_t<traits::IsOrderedSet<Collection>::value>>
: DynamicCollectionBaseSmashTypeTrait<Collection> {};

// Tagged variants.
template <typename... TaggedElements>
struct SmashTypeTrait<TaggedVariantBase<TaggedElements...>> {
  using TaggedVariantType = TaggedVariantBase<TaggedElements...>;
  static constexpr bool kIsDefined = true;
  // TaggedVariants can have values added or removed over time so they are not canonical.
  static constexpr bool kIsCanonical = false;

  // We support a maximum tag of 255.
  static_assert(TaggedVariantType::GetMaximumTagPlusOne() <= 256);

  static constexpr SizeStatus kEncodedSizeStatus = []() {
    // Find the "weakest" size status of all of the elements, using the tuple specialisation.
    constexpr SizeStatus weakest_size_status =
        SmashTypeTrait<typename TaggedVariantType::ElementsTuple>::kEncodedSizeStatus;
    if constexpr (weakest_size_status == SizeStatus::KNOWN_AT_COMPILE_TIME ||
                  weakest_size_status == SizeStatus::KNOWN_UP_FRONT) {
      // We don't know the encoded size of a tagged variant at compile time, as it can hold
      // different types, but if we know all of the inner types up front we can calculate the
      // variant encoded size up front too.
      return SizeStatus::KNOWN_UP_FRONT;
    } else {
      return SizeStatus::NOT_KNOWN;
    }
  }();

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const TaggedVariantType& value) {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_UP_FRONT);
    // We encode the tag as a single byte, then the actual held type as a property set containing
    // one property (this is so that it can be skipped if the held value in the variant is missing).
    std::size_t inner_type_encoded_size = Match(value, [](const auto& inner_value) {
      using ValueType = std::remove_const_t<std::remove_reference_t<decltype(inner_value)>>;
      if constexpr (SmashTypeTrait<ValueType>::kEncodedSizeStatus ==
                    SizeStatus::KNOWN_AT_COMPILE_TIME) {
        return SmashTypeTrait<SingleValuePropertySet<ValueType>>::kCompileTimeEncodedSize;
      } else {
        SingleValuePropertySet property_set{&inner_value};
        return SmashTypeTrait<SingleValuePropertySet<ValueType>>::GetUpFrontEncodedSize(
            property_set);
      }
    });
    return 1 + inner_type_encoded_size;
  }

  // We explicitly expose the functionality to raw encode a tagged variant given the tag and the
  // inner value. This let's us special case tagged variant encoding in smash.h without actually
  // forcing the construction of a variant.
  template <typename Encoder, EncodingTraits kTraits, typename InnerElement>
  FORCE_INLINE static void
  RawEncodeTaggedVariantElement(Encoder& encoder, WireEncoderCursor& cursor, std::uint64_t tag,
                                const InnerElement& inner_value) {
    static_assert(TypeIsInVariant<InnerElement, typename TaggedVariantType::VariantType>::value);

    // Encode the tag in a single byte. We know this is < 256 as we static_assert that above.
    SmashTypeTrait<std::uint8_t>::Encode<Encoder, kTraits>(encoder, cursor, tag);

    // And then encode the inner value using a `SingleValuePropertySet`.
    SingleValuePropertySet property_set{&inner_value};
    SmashTypeTrait<SingleValuePropertySet<InnerElement>>::template Encode<Encoder, kTraits>(
        encoder, cursor, property_set);
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const TaggedVariantType& value) {
    // Match the inner value, and use the raw encoding above to encode it.
    Match(value, [&](const auto& inner_value) {
      RawEncodeTaggedVariantElement<Encoder, kTraits>(encoder, cursor, value.GetTag(), inner_value);
    });
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  TaggedVariantType& value) {
    // Decode the tag.
    std::uint8_t tag;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeCompileTimeSizeSpace,
                                              MustDecodeCompileTimeSize>(decoder, cursor, tag)) {
      return false;
    }

    // Then set the value to the correct type.
    if (!TaggedVariantType::TryGetDefaultVariantFromTag(tag, value)) {
      // This was not a valid tag. Skip the payload by skipping a property set.
      if constexpr (MustDecodeCompileTimeSize) {
        // We do not know the size we will skip, so we should return false.
        return false;
      }

      return SkipPropertySet(decoder, cursor);
    }

    // Then decode the actual inner value as a property set.
    return Match(value, [&](auto& inner_value) {
      using ValueType = std::remove_reference_t<decltype(inner_value)>;
      SingleValuePropertySet<ValueType> property_set{&inner_value};
      return SmashTypeTrait<SingleValuePropertySet<ValueType>>::template Decode<
          AssumeCompileTimeSizeSpace, MustDecodeCompileTimeSize>(decoder, cursor, property_set);
    });
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Skip the tag.
    if (!SmashTypeTrait<std::uint8_t>::Skip<AssumeEnoughBytes>(decoder, cursor)) {
      return false;
    }

    // Skip the payload as it is always a single property set.
    return SkipPropertySet(decoder, cursor);
  }
};

// We support encoding and decoding the singleton `TaggedVariantUnknownValue` type using no bytes,
// as it is required to be encodable and decodable by the tagged variant implementation above.
template <>
struct SmashTypeTrait<TaggedVariantUnknownValue> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = false;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_AT_COMPILE_TIME;
  static constexpr std::size_t kCompileTimeEncodedSize = 0;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder&, WireEncoderCursor&, const TaggedVariantUnknownValue&) {}
  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder&, WireDecoderCursor&, TaggedVariantUnknownValue&) {
    return true;
  }
  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    return true;
  }
};

// Fixed arrays.
template <typename T, std::size_t NumElements>
struct SmashTypeTrait<std::array<T, NumElements>> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = SmashTypeTrait<T>::kIsCanonical;

  static constexpr SizeStatus kEncodedSizeStatus = []() {
    // Find the inner size status.
    constexpr SizeStatus inner_size_status = SmashTypeTrait<T>::kEncodedSizeStatus;
    if constexpr (inner_size_status == SizeStatus::KNOWN_AT_COMPILE_TIME) {
      // If we know the inner type at compile time then we know the fixed size array at compile
      // time.
      return SizeStatus::KNOWN_AT_COMPILE_TIME;
    } else {
      // Otherwise, even if we know the inner type up front, we can't calculate the array size up
      // front in O(1) time.
      return SizeStatus::NOT_KNOWN;
    }
  }();

  static constexpr std::size_t kCompileTimeEncodedSize = []() constexpr {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME);
    return SmashTypeTrait<T>::kCompileTimeEncodedSize * NumElements;
  }();

  static constexpr std::size_t kEncodedFormatMatchesMemoryLayout = []() constexpr {
    static_assert(kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME);
    return SmashTypeTrait<T>::kEncodedFormatMatchesMemoryLayout;
  }();

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const std::array<T, NumElements>& value) {
    if constexpr (kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
      if constexpr (kEncodedFormatMatchesMemoryLayout) {
        // The encoded format of this array exactly matches what we copy from memory. Just memcpy
        // the compile time size directly.
        encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(cursor, &value, sizeof(value));
      } else {
        // We can't copy the memory directly, but we do know the encoded size, so we can reserve
        // this and then encode assuming space.
        encoder.storage.template EnsureRemainingCapacity<kTraits.kAssumeEncoderCapacity>(
            cursor, kCompileTimeEncodedSize);

        for (std::size_t i = 0; i < NumElements; i++) {
          SmashTypeTrait<T>::template Encode<Encoder, true>(encoder, cursor, value[i]);
        }
      }
    } else {
      // Otherwise just encode each value, not necessarily assuming space.
      for (std::size_t i = 0; i < NumElements; i++) {
        SmashTypeTrait<T>::template Encode<Encoder, kTraits>(encoder, cursor, value[i]);
      }
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  std::array<T, NumElements>& value) {
    if constexpr (kEncodedSizeStatus == SizeStatus::KNOWN_AT_COMPILE_TIME) {
      if constexpr (kEncodedFormatMatchesMemoryLayout) {
        // The encoded format of this array exactly matches what we copy into memory. Just memcpy
        // the compile time size directly.
        if (UNLIKELY(!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(
                cursor, value.size() * sizeof(T)))) {
          return false;
        }

        memcpy(value.data(), decoder.ReadBytes(cursor, value.size() * sizeof(T)),
               value.size() * sizeof(T));
        return true;
      }
    }

    for (std::size_t i = 0; i < NumElements; i++) {
      if (!SmashTypeTrait<T>::template Decode<AssumeCompileTimeSizeSpace,
                                              MustDecodeCompileTimeSize>(decoder, cursor,
                                                                         value[i])) {
        return false;
      }
    }
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    for (std::size_t i = 0; i < NumElements; i++) {
      if (!SmashTypeTrait<T>::template Skip<AssumeEnoughBytes>(decoder, cursor)) {
        return false;
      }
    }
    return true;
  }
};

// Bitsets.
template <>
struct SmashTypeTrait<Bitset> {
  static constexpr bool kIsDefined = true;
  // Bitsets are not canonical as they do not define what comes after the set bits in the final
  // included word.
  static constexpr bool kIsCanonical = false;

  // We can calculate the encoded size in O(1).
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_UP_FRONT;

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const Bitset& value) {
    // We encode the number of cells in four bytes and then the cells themselves.
    return sizeof(std::uint32_t) + value.GetNumCells() * sizeof(std::uint64_t);
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const Bitset& value) {
    // Encode the capacity.
    DEBUG_ASSERT(value.GetNumElements() <= std::numeric_limits<std::uint32_t>::max());
    SmashTypeTrait<std::uint32_t>::Encode<Encoder, kTraits>(encoder, cursor,
                                                            value.GetNumElements());

    // Then encode the cells.
    encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(
        cursor, value.GetCellData().data(), value.GetNumCells() * sizeof(std::uint64_t));
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor, Bitset& value) {
    // Decode the capacity.
    std::uint32_t capacity;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeCompileTimeSizeSpace,
                                               MustDecodeCompileTimeSize>(decoder, cursor,
                                                                          capacity)) {
      return false;
    }

    // Deserialise the cells before making the bitset.
    std::size_t num_cells = Bitset::NumCellsForCapacity(capacity);
    if (!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(cursor,
                                                            num_cells * sizeof(std::uint64_t))) {
      return false;
    }

    // We have enough data. Allocate the bitset.
    value = Bitset{capacity};
    DEBUG_ASSERT(value.GetNumCells() == num_cells);

    // And copy the data.
    PotentiallyZeroMemcpy(value.GetCellData().data(),
                          decoder.ReadBytes(cursor, num_cells * sizeof(std::uint64_t)),
                          num_cells * sizeof(std::uint64_t));

    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Decode the capacity.
    std::uint32_t capacity;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                         capacity)) {
      return false;
    }

    // And skip the cells.
    std::size_t num_cells = Bitset::NumCellsForCapacity(capacity);
    return decoder.SkipBytes<AssumeEnoughBytes>(cursor, num_cells * sizeof(std::uint64_t));
  }
};

// Safe enums.
template <typename T>
struct SmashTypeTrait<T, std::enable_if_t<traits::IsSafeEnum<T>::value>> {
  static constexpr bool kIsDefined = true;
  // Enums are just encoded as integers so they are canonical under the assumption that the values
  // do not change.
  static constexpr bool kIsCanonical = true;

  // Safe enums must fit within 1 byte.
  static_assert(static_cast<std::uint64_t>(T::kNumValues) < 256);

  // The encoded size is always one byte.
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_AT_COMPILE_TIME;
  static constexpr std::size_t kCompileTimeEncodedSize = 1;
  static constexpr bool kGuaranteedToDecodeCompileTimeSize = true;
  static constexpr bool kCanTryDecodeFromSpan = true;
  static constexpr std::size_t kEncodedFormatMatchesMemoryLayout = false;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor, const T& value) {
    // Encode as a single byte.
    DEBUG_ASSERT(static_cast<std::uint64_t>(value) < 256);
    SmashTypeTrait<std::uint8_t>::Encode<Encoder, kTraits>(encoder, cursor,
                                                           static_cast<std::uint64_t>(value));
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor, T& value) {
    // Decode as a single byte.
    std::uint8_t byte;
    if (!SmashTypeTrait<std::uint8_t>::Decode<AssumeCompileTimeSizeSpace,
                                              MustDecodeCompileTimeSize>(decoder, cursor, byte)) {
      return false;
    }

    value = static_cast<T>(byte);
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Skip one byte.
    return decoder.SkipBytes<AssumeEnoughBytes>(kCompileTimeEncodedSize);
  }
};

// Byte spans.
template <>
struct SmashTypeTrait<ByteSpanConst> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = true;

  // The encoded size can be calculated in O(1) time.
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::KNOWN_UP_FRONT;

  FORCE_INLINE static constexpr std::size_t GetUpFrontEncodedSize(const ByteSpanConst& value) {
    // We encode the number of bytes with 4 bytes, followed by the bytes themselves.
    return sizeof(std::uint32_t) + value.size();
  }

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const ByteSpanConst& value) {
    // Encode the number of bytes.
    DEBUG_ASSERT(value.size() <= std::numeric_limits<std::uint32_t>::max());
    SmashTypeTrait<std::uint32_t>::Encode<Encoder, kTraits>(encoder, cursor, value.size());

    // Then encode the bytes themselves.
    encoder.template WriteBytes<kTraits.kAssumeEncoderCapacity>(cursor, value.data(), value.size());
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  ByteSpanConst& value) {
    // Decode the number of bytes.
    std::uint32_t number_of_bytes;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeCompileTimeSizeSpace,
                                               MustDecodeCompileTimeSize>(decoder, cursor,
                                                                          number_of_bytes)) {
      return false;
    }

    // Then see if we have this many bytes.
    if (!decoder.HasEnoughBytes<AssumeCompileTimeSizeSpace>(cursor, number_of_bytes)) {
      // We don't have enough bytes in the decoder.
      return false;
    }

    // Read the bytes.
    value = ByteSpanConst(
        reinterpret_cast<const std::uint8_t*>(decoder.ReadBytes(cursor, number_of_bytes)),
        number_of_bytes);
    return true;
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // Decode the number of bytes.
    std::uint32_t number_of_bytes;
    if (!SmashTypeTrait<std::uint32_t>::Decode<AssumeEnoughBytes, false>(decoder, cursor,
                                                                         number_of_bytes)) {
      return false;
    }

    // Try and skip this many bytes.
    return decoder.SkipBytes<AssumeEnoughBytes>(cursor, number_of_bytes);
  }
};

// Miscellaneous types which are not able to include the smash library themselves.
template <>
struct SmashTypeTrait<HashableHash> : SmashTypeTrait<Hash> {
  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const HashableHash& value) {
    SmashTypeTrait<Hash>::Encode<Encoder, kTraits>(encoder, cursor, value.value);
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  HashableHash& value) {
    return SmashTypeTrait<Hash>::Decode<AssumeCompileTimeSizeSpace, MustDecodeCompileTimeSize>(
        decoder, cursor, value.value);
  }
};
template <>
struct SmashTypeTrait<HashableAddress> : SmashTypeTrait<Address> {
  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const HashableAddress& value) {
    SmashTypeTrait<Address>::Encode<Encoder, kTraits>(encoder, cursor, value.address);
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  HashableAddress& value) {
    return SmashTypeTrait<Address>::Decode<AssumeCompileTimeSizeSpace, MustDecodeCompileTimeSize>(
        decoder, cursor, value.address);
  }
};

}  // namespace detail
}  // namespace somnia::smash