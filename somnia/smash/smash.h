#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/smash/property.h"
#include "somnia/smash/type_traits.h"
#include "somnia/smash/wire_encoding.h"

// Smash is a serialisation and deserialisation library which is:
//
// * Very fast.
//
//   It auto detects when it can do encoding or decoding at compile time, leading to extremely fast
//   runtime where possible (and it is still very fast when this is not possible!). The speed aims
//   to be competitive with reading or writing from the struct in normal code.
//
// * Backwards and forwards compatible.
//
//   Properties can be added or removed from types as the versions evolve, and any version can still
//   encode or decode any other version (with missing fields initialised to a struct's default).
//
// * Space efficient.
//
//   We pay a very small encoded space overhead for the backwards and forwards compatibility
//   compared to other formats like protobuf or flatbuffers. This is 1 bit per property that has
//   ever been on the struct, along with a single varint encoded length for the struct.
//
// * Defined in C++, as normal structs.
//
//   The format is just defined from normal C++ structs, and a method you add to "collect" the
//   properties on that struct. This avoids a custom schema, a custom compiler, a custom code
//   generator, etc. The lack of interop types also allows the serilisation and deserilisation to be
//   inlined straight into the callsite, meaning your compiler will often optimise away the
//   deserialisation of fields you do not use in the call site.
//
// * Partially canonical.
//
//   Some Smash types are defined to be canonical, meaning they have a strictly unique serialised
//   format. These canonical types are then able to be used as hashable types, as all nodes will
//   agree on the hash. The compiler knows at compile time which types are canonical (including
//   recursive types), so it can only allow canonical types in the hashing functions below.
//
// ## How to use Smash
//
// Smash is able to serialise and deseralise a range of different built in types, but most
// importantly it can also work with your own structs. To do so, you add a method onto your struct
// which will "collect" the properties on your struct:
//
// struct MyTest {
//     std::uint32_t a;
//     std::string b;
//     std::uint32_t c;
//
//     auto CollectProperties() const {
//         return smash::Properties(a, b, c);
//     }
// };
//
// This will, as you might expect, serialise a, b, and c on your struct. These fields can be a wide
// range of types, including other user structs that have `CollectProperties`, dynamic collections,
// etc.
//
// You can then serialise this type by calling `auto buffer = smash::SerialiseToBuffer(my_test);`,
// and deserialise with `bool success = smash::DeserialiseFromBuffer(buffer, my_test)`.
//
// ### Changing a struct
//
// So say a month later you come back and want to change MyTest, by removing `b` and adding a new
// field `d`.
//
// There are three incredibly important rules when using Smash!
//
// 1. **You must add new properties to the _end_ of `smash::Properties(...)`.**
//
// 2. **You must never remove properties from `smash::Properties(...)`, instead replace them with
//    `smash::Tombstone<T>()`.**
//
// 3. **The type of a property in `smash::Properties(...)` can never be changed. If you need to
//    change a type, a tombstone must be left and a new property added to the end.**
//
// Following these rules is essential to maintaining backwards and forwards compatibility, while
// retaining speed and space efficiency.
//
// In our example (note that order on the actual struct doesnt matter, its only order in the
// `smash::Properties(...)` that matters), this would be:
//
// struct MyTest {
//     std::uint32_t a;
//     Optional<std::string> d;
//     std::uint32_t c;
//
//     auto CollectProperties() const {
//         return smash::Properties(a, smash::Tombstone<std::string>(), c, d);
//     }
// };
//
// ## Tombstoning a deleted struct
//
// If you have to keep your tombstones around, what happens when you delete a struct used as a
// property? If we made you keep a `smash::Tombstone<MyDeletedStruct>`, you would have to keep
// `MyDeletedStruct` around, in some sort of code graveyard.
//
// Smash has a special type, used for a tombstone of any user struct: `smash::TombstonedStruct`,
// used like:
//
// ```
// auto CollectProperties() const {
//     return smash::Properties(a, smash::Tombstone<smash::TombstonedStruct>(),
//                              c, smash::Tombstone<std::vector<smash::TombstonedStruct>>());
// }
// ```
//
// ## Property set prefix versions
//
// For some use-cases, it is desirable to encode a prefix of properties in a Smash property set
// (`smash::Properties`), with the serialised format identical to if the call to `smash::Properties`
// only had that prefix. An example of this use-case is when you are using the Smash serialised
// format as a hash committed snapshot, that you need to remain backwards compatible. In this case,
// if you add a property in a hard fork, you still need to be able to encode the exact serialised
// format before the hard fork during replay.
//
// Smash provides a feature called "property set prefix versions" to enable this. You can use a
// user-defined enum class to control which "prefix" of the property set you want to encode, and
// then you can pass an instance of that enum at encode time to only encode that prefix.
//
// To implement this on a struct, you define some enum, and then implement this method on your
// struct:
//
// ```
// enum class MyValueVersion { HARD_FORK_0, HARD_FORK_1 };
//
// static consteval std::uint64_t
// GetSmashPropertySetPrefixSizeForPrefixVersion(MyValueVersion version) {
//   switch (version) {
//   case MyValueVersion::HARD_FORK_0:
//     return 1;
//   case MyValueVersion::HARD_FORK_1:
//     return 2;
//   }
// }
// ```
//
// Then when encoding, you can use:
//
// ```
// smash::SerialiseToBufferWithPrefixVersions(my_type,
//                                            std::make_tuple(MyValueVersion::HARD_FORK_0));
// ```
//
// to encode an old prefix. You must pass in a tuple containing at least all version enums used by
// any nested property set being encoded.
//
// Note that any property set prefix is compatible with a Smash decoder (as its as if the struct was
// encoded with an older binary version).
//
// ## How it works
//
// Smash encodes a struct with the following data, in order:
//
// 1. A varint encoded bitset containing which of the `smash::Properties(...)` it was encoded with
//    are present vs which were tombstones.
//
// 2. The number of encoded bytes of all present (non tombstone) properties that were encoded.
//
// 3. Every present property, encoded in order with no data in between.
//
// When decoding, Smash first compares (1) to it's own properties bitset. If this matches, we know
// that the `smash::Properties(...)` that the encoding binary had exactly matches what we have. We
// can therefore immediately decode the properties, in the same order we have locally. This is
// called the "fast path".
//
// If the encoding binary had different present properties, they will have a different bitset to the
// decoding binary. If this is the case, we hit the "slow path". In this case, we iterate through
// the encoded bitset, deserialising whatever properties were encoded, whether they are locally
// tombstones or not (and just throwing away the result if we locally have a tombstone). If the
// encoding binary had more properties than the decoding binary, the decoding binary will just skip
// to the end of the struct using the second encoded varint (the number of encoded bytes).
//
// ### Why is this fast?
//
// The fast path is fast, because after a single check we know _at compile time_, which properties
// were encoded in exactly what order. For many types, this compile time knowledge lets the entire
// decoding process optimise down to simple mov operations, equivalent to interacting with your
// struct like normal.
//
// Smash does a lot of work to determine what it knows about the encoded struct at _compile time_,
// and doing as much of the heavy lifting as possible at compile time. For example, the varint
// encoded bitsets are always encoded at compile time, and Smash will detect when it knows the
// encoded size at compile time, and if so it will encode the second varint then too.
//
// ## Why is it called Smash?
//
// It kind of "smashes" the properties straight into your user-defined struct? I dunno kind of gave
// me that vibe..... also an ode to that horrible instant mash I had to eat as a kid...
//
namespace somnia::smash {

// This is an encoder capable of encoding multiple data types into the same buffer.
template <bool kCanonicalOnly, typename PrefixVersionsTupleTemplate = std::tuple<>>
struct BaseSmashEncoder {
  BaseSmashEncoder() {
    // Initialise the cursor.
    wire_encoder.storage.Reset(cursor);
  }

  FORCE_INLINE ByteSpanConst GetBuffer() const {
    return wire_encoder.storage.GetBuffer(cursor);
  }

  // This encoder is reset after this call.
  FORCE_INLINE void MoveIntoVector(std::vector<std::uint8_t>& output) {
    wire_encoder.storage.MoveIntoVector(cursor, output);
  }

  FORCE_INLINE std::uint64_t NumBytesEncoded() const {
    return wire_encoder.storage.NumBytesEncoded(cursor);
  }

  void TrimToNumBytes(std::size_t num_bytes) {
    wire_encoder.storage.TrimToNumBytes(cursor, num_bytes);
  }

  FORCE_INLINE void Reset() {
    wire_encoder.storage.Reset(cursor);
  }

  inline void WriteBytes(ByteSpanConst bytes) {
    wire_encoder.template WriteBytes<false>(cursor, bytes.data(), bytes.size());
  }

  inline void WriteBytes(const void* pointer, std::size_t bytes) {
    wire_encoder.template WriteBytes<false>(cursor, pointer, bytes);
  }

  template <typename T>
  FORCE_INLINE void Write(const T& value) {
    static_assert(detail::SmashTypeTrait<T>::kIsDefined,
                  "This is not a valid Smash type. Consider adding CollectProperties.");
    static_assert(!kCanonicalOnly || detail::SmashTypeTrait<T>::kIsCanonical,
                  "This is not a canonical type.");
    detail::SmashTypeTrait<T>::template Encode<decltype(wire_encoder),
                                               detail::EncodingTraits::Default()>(wire_encoder,
                                                                                  cursor, value);
  }

  template <typename T>
  static FORCE_INLINE std::size_t GetEncodedSizeForBasicType(const T& value) {
    using TypeTraits = detail::SmashTypeTrait<T>;
    static_assert(TypeTraits::kIsDefined,
                  "This is not a valid Smash type. Consider adding CollectProperties.");
    static_assert(TypeTraits::kEncodedSizeStatus == detail::SizeStatus::KNOWN_AT_COMPILE_TIME ||
                      TypeTraits::kEncodedSizeStatus == detail::SizeStatus::KNOWN_UP_FRONT,
                  "This type cannot have its size determined via this method.");
    if constexpr (TypeTraits::kEncodedSizeStatus == detail::SizeStatus::KNOWN_AT_COMPILE_TIME) {
      return TypeTraits::kCompileTimeEncodedSize;
    } else if constexpr (TypeTraits::kEncodedSizeStatus == detail::SizeStatus::KNOWN_UP_FRONT) {
      return TypeTraits::GetUpFrontEncodedSize(value);
    } else {
      UNREACHABLE
    }
  }

  template <typename T>
  FORCE_INLINE std::size_t GetFixedEncodedSizeForType() const {
    using TypeTraits = detail::SmashTypeTrait<T>;

    if constexpr (!detail::HasCollectProperties<T>::value) {
      // If this is a basic smash type, just return the compile time size.
      static_assert(TypeTraits::kEncodedSizeStatus == detail::SizeStatus::KNOWN_AT_COMPILE_TIME);
      return TypeTraits::kCompileTimeEncodedSize;
    } else {
      // This type implements `CollectProperties`, decide its property set.
      using PropertySet = TypeTraits::PropertySet;

      if constexpr (TypeTraits::kIsPrefixVersionedPropertySet) {
        // This is a prefix versioned property set, so we can't resolve the size of this type in
        // compile time since it's dependent on a version given at runtime. However, since we
        // mandate a fixed size here, we must be sure that any given version would always have a
        // fixed size that can always be known ahead of time. We can know this for sure by checking
        // that the entire property set has a compile time known size, since this accounts for every
        // member across all versions.
        static_assert(PropertySet::GetEncodedPropertiesSizeStatus() ==
                      detail::SizeStatus::KNOWN_AT_COMPILE_TIME);

        // Retrieve the version type, which must be included in the version tuple given to this
        // encoder.
        using VersionType =
            typename detail::HasGetSmashPropertySetPrefixSizeForPrefixVersion<T>::VersionType;
        static_assert(traits::TupleHasType<VersionType, PrefixVersionsTupleTemplate>::value,
                      "Encoder versions missing property set version type");

        // Load the version instance of this version type from the encoder.
        VersionType encoded_version =
            std::get<VersionType>(wire_encoder.storage.user_versions_tuple);

        // Then work out the encoded size of the value given the current version type.
        return EnumSwitch<VersionType>(encoded_version, [&](auto version) -> std::size_t {
          // Get the number of properties for this version.
          constexpr std::uint64_t num_properties =
              T::GetSmashPropertySetPrefixSizeForPrefixVersion(version);

          // Then build a property set with only this number
          // of properties.
          return PropertySet::template PrefixedPropertySetType<
              num_properties>::GetFullEncodedSizeAtCompileTime();
        });
      } else {
        // This is a non-versioned property set. Use the default property set.
        return PropertySet::GetFullEncodedSizeAtCompileTime();
      }
    }

    UNREACHABLE
    return 0;
  }

  // This is a special case helper, where we can serialise a tagged variant, without actually
  // needing to construct the variant itself, just a const reference to one of the elements.
  template <typename TaggedVariantType, typename T>
  FORCE_INLINE void WriteVariantElement(const T& value)
    requires(!kCanonicalOnly)
  {
    // Get the tag for this element.
    constexpr std::size_t tag = TaggedVariantType::template GetTagOfType<T>();

    // And encode this using the tagged variant type specialisation.
    detail::SmashTypeTrait<TaggedVariantType>::template RawEncodeTaggedVariantElement<
        decltype(wire_encoder), detail::EncodingTraits::Default()>(wire_encoder, cursor, tag,
                                                                   value);
  }

protected:
  detail::WireEncoder<detail::DynamicWireEncoderStorage<PrefixVersionsTupleTemplate>> wire_encoder;
  detail::WireEncoderCursor cursor;
};

using SmashEncoder = BaseSmashEncoder<false>;
using CanonicalSmashEncoder = BaseSmashEncoder<true>;

// See `Property set prefix versions` documentation above.
template <typename PrefixVersionsTuple>
struct PrefixVersionedSmashEncoder : BaseSmashEncoder<false, PrefixVersionsTuple> {
  PrefixVersionedSmashEncoder(PrefixVersionsTuple versions) {
    SetVersions(versions);
  }

  void SetVersions(PrefixVersionsTuple versions) {
    this->wire_encoder.storage.user_versions_tuple = versions;
  }
};

struct SmashDecoder {
  SmashDecoder(ByteSpanConst buffer) : wire_decoder{buffer} {
    // Initialise the cursor.
    wire_decoder.Reset(cursor);
  }

  SmashDecoder(std::string_view buffer) : SmashDecoder(StringViewToByteSpan(buffer)) {}

  FORCE_INLINE std::size_t BytesRemaining() const {
    return wire_decoder.BytesRemaining(cursor);
  }

  FORCE_INLINE std::size_t BytesRead() const {
    return wire_decoder.BytesRead(cursor);
  }

  template <typename T>
  NO_DISCARD FLATTEN FORCE_INLINE bool TryRead(T& value) {
    static_assert(detail::SmashTypeTrait<T>::kIsDefined,
                  "This is not a valid Smash type. Consider adding CollectProperties.");
    return detail::SmashTypeTrait<T>::template Decode<false, false>(wire_decoder, cursor, value);
  }

  template <typename T>
  NO_DISCARD FLATTEN FORCE_INLINE bool TrySkip() {
    static_assert(detail::SmashTypeTrait<T>::kIsDefined,
                  "This is not a valid Smash type. Consider adding CollectProperties.");
    return detail::SmashTypeTrait<T>::template Skip<false>(wire_decoder, cursor);
  }

  NO_DISCARD FLATTEN FORCE_INLINE bool TryReadBytes(std::size_t num_bytes, const void*& pointer) {
    if (!wire_decoder.HasEnoughBytes<false>(cursor, num_bytes)) {
      // We do not have enough bytes to read.
      return false;
    }

    // Get the byte pointer.
    pointer = wire_decoder.ReadBytes(cursor, num_bytes);
    return true;
  }

private:
  detail::WireDecoder wire_decoder;
  detail::WireDecoderCursor cursor;
};

// The returned data is valid until the next call to SerialiseToBuffer on the same thread.
template <typename T>
static FORCE_INLINE ByteSpanConst SerialiseToBuffer(const T& value) {
  static_assert(detail::SmashTypeTrait<T>::kIsDefined,
                "This is not a valid Smash type. Consider adding CollectProperties.");

  if constexpr (detail::SmashTypeTrait<T>::kEncodedSizeStatus ==
                detail::SizeStatus::KNOWN_AT_COMPILE_TIME) {
    // The encoded size of this type is known at compile time. Allocate thread_local storage to
    // encode this type into.
    static thread_local detail::WireEncoder<
        detail::StaticWireEncoderStorage<detail::SmashTypeTrait<T>::kCompileTimeEncodedSize>>
        encoder;

    // And then encode the type into this space, assuming space in the encoder.
    detail::WireEncoderCursor cursor;
    encoder.storage.Reset(cursor);
    detail::SmashTypeTrait<T>::template Encode<
        decltype(encoder), detail::EncodingTraits::Default().AssumingEncoderCapacity()>(
        encoder, cursor, value);

    // And return a span to that.
    return encoder.storage.GetBuffer(cursor);
  } else {
    // Otherwise, keep a thread local encoder, and use that.
    static thread_local detail::WireEncoder<detail::DynamicWireEncoderStorage<>> encoder;
    detail::WireEncoderCursor cursor;
    encoder.storage.Reset(cursor);
    detail::SmashTypeTrait<T>::template Encode<decltype(encoder),
                                               detail::EncodingTraits::Default()>(encoder, cursor,
                                                                                  value);
    return encoder.storage.GetBuffer(cursor);
  }
}

// See `Property set prefix versions` documentation above. The buffer is valid until the next call
// to `SerialiseToBufferWithPrefixVersions`.
template <typename T, typename PrefixVersionsTuple>
FORCE_INLINE ByteSpanConst SerialiseToBufferWithPrefixVersions(const T& value,
                                                               PrefixVersionsTuple versions) {
  static_assert(detail::SmashTypeTrait<T>::kIsDefined,
                "This is not a valid Smash type. Consider adding CollectProperties.");

  // Encode the value.
  static thread_local PrefixVersionedSmashEncoder<PrefixVersionsTuple> encoder{{}};
  encoder.Reset();
  encoder.SetVersions(versions);
  encoder.Write(value);

  // And return the buffer.
  return encoder.GetBuffer();
}

template <typename T>
static constexpr bool IsValidSmashType = detail::SmashTypeTrait<T>::kIsDefined;

// This type's size is always known at compile time.
template <typename T>
static constexpr bool SerialisedSizeKnownAtCompileTime =
    detail::SmashTypeTrait<T>::kEncodedSizeStatus == detail::SizeStatus::KNOWN_AT_COMPILE_TIME;

template <typename T>
static constexpr bool HasGetPrefixSizeForPrefixVersion =
    detail::HasGetSmashPropertySetPrefixSizeForPrefixVersion<T>::value;

template <typename T>
static constexpr bool HasSmashVersionType = detail::HasSmashPrefixVersionEnum<T>::value;

// This type's size is either known at compile time, or it's a versioned type whose full member set
// has a size known at compile time; meaning we are guaranteed to know the exact size of any
// instance of the type given some version.
template <typename T>
static constexpr bool VersionedSerialisedSizeKnownAtCompileTime() {
  if constexpr (SerialisedSizeKnownAtCompileTime<T>) {
    return true;
  } else {
    return HasGetPrefixSizeForPrefixVersion<T> &&
        detail::SmashTypeTrait<T>::PropertySet::GetEncodedPropertiesSizeStatus() ==
        detail::SizeStatus::KNOWN_AT_COMPILE_TIME;
  }
};

template <typename T>
static consteval std::size_t GetCompileTimeSerialisedSize() {
  static_assert(detail::SmashTypeTrait<T>::kEncodedSizeStatus ==
                detail::SizeStatus::KNOWN_AT_COMPILE_TIME);
  return detail::SmashTypeTrait<T>::kCompileTimeEncodedSize;
}

template <typename T>
static std::vector<std::uint8_t> SerialiseToVector(const T& value) {
  // Encode the value.
  SmashEncoder encoder;
  encoder.Write(value);

  // Then move the vector out.
  std::vector<std::uint8_t> vector;
  encoder.MoveIntoVector(vector);
  return vector;
}

template <typename T>
NO_DISCARD FORCE_INLINE bool DeserialiseFromBuffer(ByteSpanConst buffer, T& value) {
  static_assert(IsValidSmashType<T>,
                "This is not a valid Smash type. Consider adding CollectProperties.");

  // Decode using the SmashDecoder.
  SmashDecoder decoder{buffer};
  if (UNLIKELY(!decoder.TryRead(value))) {
    return false;
  }

  // We must have reached the end of the decoder.
  return decoder.BytesRemaining() == 0;
}

template <typename T>
NO_DISCARD FORCE_INLINE bool DeserialiseFromBuffer(std::string_view buffer, T& value) {
  return DeserialiseFromBuffer(StringViewToByteSpan(buffer), value);
}

template <typename T>
FORCE_INLINE void DeserialiseFromBufferChecked(ByteSpanConst buffer, T& value) {
  bool result = DeserialiseFromBuffer(buffer, value);
  RELEASE_ASSERT(result);
}

template <typename T>
FORCE_INLINE T DeserialiseFromBufferChecked(ByteSpanConst buffer) {
  T value;
  DeserialiseFromBufferChecked(buffer, value);
  return value;
}

namespace detail {

// This is a wrapper which lets a reference of any type become a PresentProperty, while still
// allowing the TombstoneProperty to remain as a tombstone.
template <typename T>
struct PropertiesReferenceWrapper {
  using PropertyType = PresentProperty<T>;
};
template <typename T>
struct PropertiesReferenceWrapper<TombstoneProperty<T>> {
  using PropertyType = TombstoneProperty<T>;
};

}  // namespace detail

// This is what is called in the user implementation of `CollectProperties`. It returns a property
// set of the properties.
template <typename... PropertyTypes>
inline auto Properties(const PropertyTypes&... properties) {
  auto properties_tuple = std::make_tuple(
      typename detail::PropertiesReferenceWrapper<PropertyTypes>::PropertyType(properties)...);
  return detail::PropertySet{properties_tuple};
}

// Instead of implementing `CollectProperties`, a type can implement `CollectFixedProperties`, which
// is a contract to never change the properties in this property set. This is encoded equivalently
// to a tuple of these properties, meaning if all included types are canonical, this struct will be
// canonical.
//
// Due to this type then being fixed, you cannot include tombstones.
//
// Example:
// ```
// auto CollectFixedProperties() const {
//     return smash::FixedProperties(a, b, c);
// }
// ```
template <typename... PropertyTypes>
inline auto FixedProperties(const PropertyTypes&... properties) {
  // Create a tuple of the references directly. We cast to a mutable reference so that we can decode
  // into the value, same as the PresentProperty.
  return std::tuple<PropertyTypes&...>{const_cast<PropertyTypes&>(properties)...};
}

// Convenience wrapper to create a tombstone.
template <typename T>
inline constexpr detail::TombstoneProperty<T> Tombstone() {
  return detail::TombstoneProperty<T>();
}

namespace detail {

// This is a type used to get a templated string in `HashMessage` below.
template <size_t N>
struct StringLiteral {
  constexpr StringLiteral(const char (&str)[N]) {
    std::copy_n(str, N, value);
  }

  char value[N];

  std::array<char, N + 1> AsNullTerminatedArray() const {
    std::array<char, N + 1> array;
    memcpy(&array, &value, N);
    array[N] = 0;
    return array;
  }
};
}  // namespace detail

// `HashValue` can be used to get a stable hash for a given value. All nodes who pass in the same
// types and the same value will get the same hash, no matter which binary version they are on.
//
// Smash guarantees this by only allowing properties whose "serialised format" can never change,
// called "canonical" properties, for example integers, byte arrays, strings, etc. An example of an
// exception to this is Smash property sets (or user-defined structs). These are backwards and
// forwards compatible which means the format could change if a developer adds or removes a property
// in the struct being passed in here. Another example is maps or sets, as their serialised format
// can validly be in any order.
template <typename PropertyType>
inline auto HashValue(const PropertyType& property) {
  static_assert(
      decltype(detail::PresentProperty(property))::ValueTypeTraits::kIsCanonical,
      "You cannot hash a value which is not canonical (e.g. property sets or unordered maps).");

  // We can safely hash the serialised format as we know the serialised format will never change.
  return BLAKE3::HashData(smash::SerialiseToBuffer(property));
}

// `HashCombine` is another version which hashes multiple values together. It is identical to a call
// to HashValue with a tuple of these values.
//
// Example:
//
// ```
// Address a = AddressFromInt(10);
// std::uint64_t b = 5;
// std::string c = "this is a test";
// std::vector<std::uint8_t> d = {1, 2, 3, 4, 5};
//
// Hash hash = smash::HashCombine(a, b, c, d);
// ```
//
template <typename... PropertyTypes>
inline auto HashCombine(const PropertyTypes&... properties) {
  // Encode a tuple of the given property references.
  auto properties_tuple = std::tuple<const PropertyTypes&...>{properties...};
  return HashValue(properties_tuple);
}

// `HashMessage` is a version of `HashCombine` which also requires the caller to pass in a templated
// static string, used as a "tag". This differentiates message types which so happen to have the
// same list of values. This is a safety mechanism for hashes used in signatures.
//
// Example:
//
// ```
// Address a = AddressFromInt(10);
// std::uint64_t b = 5;
// std::string c = "this is a test";
// std::vector<std::uint8_t> d = {1, 2, 3, 4, 5};
//
// Hash hash = smash::HashMessage<"test">(a, b, c, d);
// ```
//
template <detail::StringLiteral kTag, typename... PropertyTypes>
inline auto HashMessage(const PropertyTypes&... properties) {
  // Hash combine the null terminated tag, then the number of properties, then the properties
  // themselves.
  auto properties_tuple = std::make_tuple(detail::PresentProperty(properties)...);
  std::uint32_t num_properties = std::tuple_size_v<decltype(properties_tuple)>;
  return HashCombine(kTag.AsNullTerminatedArray(), num_properties, properties...);
}

// This is a wrapper type which can be used to avoid deserialising the value when the owning struct
// is being deserialised. They are smash serialised as an encoded byte buffer, so cannot be replaced
// without adding a new property and tombstoning the old one.
template <typename T>
struct LazilyDeserialised {
  LazilyDeserialised() {
    deserialised_format.emplace();
  }

  LazilyDeserialised(T value) : deserialised_format{std::move(value)} {}

  template <typename Output>
  auto FormatTo(Output output) const {
    return fmt::format_to(output, "{}", Get());
  }

  // We allow a const version of get, despite it adding in the deserialised value, as the serialised
  // and deserialised formats are semantically equivalent. This lets one run a getter on a const
  // reference object which in practice is very useful.
  const T& GetAssumingValid() const {
    if (serialised_format) {
      // This value has not been deserialised yet. Deserialise it assuming a valid encoded format.
      DEBUG_ASSERT(!deserialised_format);
      deserialised_format = DeserialiseFromBufferChecked<T>(*serialised_format);
      serialised_format.reset();
    }

    DEBUG_ASSERT(deserialised_format);
    return *deserialised_format;
  }

  Optional<const T&> Get() const {
    if (serialised_format) {
      // This value has not been deserialised yet. Deserialise it assuming a valid encoded format.
      DEBUG_ASSERT(!deserialised_format);
      deserialised_format.emplace();
      if (!DeserialiseFromBuffer<T>(*serialised_format, *deserialised_format)) {
        return std::nullopt;
      }

      serialised_format.reset();
    }

    DEBUG_ASSERT(deserialised_format);
    return *deserialised_format;
  }

  T& GetAssumingValid() {
    return const_cast<T&>(const_cast<const LazilyDeserialised&>(*this).GetAssumingValid());
  }

  Optional<T&> Get() {
    return const_cast<const LazilyDeserialised&>(*this).Get().map(
        [](const T& value) { return const_cast<T&>(value); });
  }

  bool operator==(const LazilyDeserialised& other) const {
    return Get() == other.Get();
  }

  bool operator!=(const LazilyDeserialised& other) const {
    return Get() != other.Get();
  }

private:
  friend struct detail::SmashTypeTrait<LazilyDeserialised<T>>;

  mutable Optional<std::vector<std::uint8_t>> serialised_format;
  mutable Optional<T> deserialised_format;
};

template <typename T>
struct detail::SmashTypeTrait<LazilyDeserialised<T>> {
  static constexpr bool kIsDefined = true;
  static constexpr bool kIsCanonical = false;
  static constexpr SizeStatus kEncodedSizeStatus = SizeStatus::NOT_KNOWN;

  template <typename Encoder, EncodingTraits kTraits>
  FORCE_INLINE static void Encode(Encoder& encoder, WireEncoderCursor& cursor,
                                  const LazilyDeserialised<T>& value) {
    if (value.serialised_format) {
      // The value has already been left in its serialised format. Encode that.
      SmashTypeTrait<ByteSpanConst>::Encode<Encoder, kTraits>(encoder, cursor,
                                                              *value.serialised_format);
    } else {
      // The value is currently deserialised. Encode it in a dedicated encoder, and then encode the
      // serialised format.
      static thread_local SmashEncoder value_encoder;
      value_encoder.Reset();
      DEBUG_ASSERT(value.deserialised_format);
      value_encoder.Write<T>(*value.deserialised_format);
      SmashTypeTrait<ByteSpanConst>::Encode<Encoder, kTraits>(encoder, cursor,
                                                              value_encoder.GetBuffer());
    }
  }

  template <bool AssumeCompileTimeSizeSpace, bool MustDecodeCompileTimeSize>
  FORCE_INLINE static bool Decode(WireDecoder& decoder, WireDecoderCursor& cursor,
                                  LazilyDeserialised<T>& value) {
    // Deserialise as a vector into the serialised format.
    value.deserialised_format.reset();
    value.serialised_format.emplace();
    return SmashTypeTrait<std::vector<std::uint8_t>>::Decode<AssumeCompileTimeSizeSpace,
                                                             MustDecodeCompileTimeSize>(
        decoder, cursor, *value.serialised_format);
  }

  template <bool AssumeEnoughBytes>
  FORCE_INLINE static bool Skip(WireDecoder& decoder, WireDecoderCursor& cursor) {
    // The encoded format is a vector.
    return SmashTypeTrait<std::vector<std::uint8_t>>::Skip<AssumeEnoughBytes>(decoder, cursor);
  }
};

// Smash requires a little endian machine, as it directly copies integrals in and out of the
// serialised buffer.
static_assert(IsLittleEndian());

}  // namespace somnia::smash