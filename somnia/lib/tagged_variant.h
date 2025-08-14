#pragma once

#include "somnia/lib/common_basic.h"
#include "somnia/lib/optional.h"
#include <variant>

// A TaggedVariant is a version of `std::variant` which tags each type with an number, the tag. The
// tags do not need to be incrementing, and they can skip values, similarly to an enum.
//
// You can then construct the TaggedVariant from a tag, or get the tag of a specific TaggedVariant
// instance.
//
// The main use case is for serialising and deserialising variants in a backwards and forwards
// compatible way, as you can safely add or remove variant elements as it is the tag (not the index)
// which is encoded.
//
// You can create a tagged variant with:
//
// ```
// TaggedVariant<TaggedElement<int, 1>, TaggedElement<std::string, 3>> my_variant;
// ```
//
// All tags must start from 1.
//
// You can then use the tagged variant wherever you normally use a std::variant, as this will
// inherit from `std::variant<int, std::string>`.
//
// ## Missing elements
//
// A TaggedVariant can be encoded and decoded using Smash in a backwards and forwards compatible
// way. If the process is locally missing a tag which the variant was encoded with, the
// TaggedVariant will hold a `TaggedVariantUnknownValue` type, which will need to be handled if this
// variant is used in a Match.
//
// ## Tombstones
//
// When you remove a tag, you need to leave a "tombstone" in place, which will stop anybody from
// re-using the removed tag in the future. This is important to remain backwards compatible when
// using tagged variants for encoding.
//
// The syntax, for two tombstones 0 and 5 is:
//
// ```
// TaggedVariantWith<TaggedTombstones<0, 5>, TaggedElement<std::string, 2>>`.
// ```
namespace somnia {

template <typename T, std::size_t Tag>
struct TaggedElement {
  using Type = T;
  static constexpr std::size_t kTag = Tag;
};

template <std::size_t... Tags>
struct TaggedTombstones {
  using TagsTuple = std::tuple<std::integral_constant<std::size_t, Tags>...>;
};

// A TaggedVariant will hold this type if it was decoded from an unknown tag.
struct TaggedVariantUnknownValue {
  bool operator==(const TaggedVariantUnknownValue&) const {
    return true;
  }
};

// We use a special tag, zero, for a `TaggedVariantUnknownValue`, which is required as all elements
// of a TaggedVariant requires a tag. The TaggedVariant will not compile if a user tries to re-use
// this tag, as it detects duplicates.
using TaggedVariantUnknownValueTaggedElement = TaggedElement<TaggedVariantUnknownValue, 0>;

template <typename TaggedTombstones, typename... TaggedElements>
struct TaggedVariantBase : std::variant<typename TaggedElements::Type...> {
  // This is the std::variant of the actual user types, without the tags.
  using VariantType = std::variant<typename TaggedElements::Type...>;
  // This is a tuple of all of the actual user types, without the tags.
  using ElementsTuple = std::tuple<typename TaggedElements::Type...>;
  // This is a tuple of all of the tagged types.
  using TaggedElementsTuple = std::tuple<TaggedElements...>;

  // Pass on the std::variant constructors.
  TaggedVariantBase() {
    // Verify that all of the tags are unique and non zero (as we use the zero tag for
    // `TaggedVariantUnknownValue`)
    (([&](auto tagged_element) {
       if constexpr (!std::is_same_v<typename decltype(tagged_element)::Type,
                                     TaggedVariantUnknownValue>) {
         static_assert(tagged_element.kTag != 0, "All tags must start from 1.");
       }

       static_assert(CountInstancesOfTagIncludingTombstones(tagged_element.kTag) == 1,
                     "All tags must be unique.");
     }(TaggedElements{})),
     ...);
  }

  TaggedVariantBase(const TaggedVariantBase&) = default;
  TaggedVariantBase(TaggedVariantBase&&) = default;
  TaggedVariantBase& operator=(const TaggedVariantBase&) = default;
  TaggedVariantBase& operator=(TaggedVariantBase&&) = default;
  template <typename T>
  TaggedVariantBase(T&& element) noexcept : VariantType(std::forward<T>(element)) {}
  template <typename T, typename... Args>
  explicit TaggedVariantBase(std::in_place_type_t<T> tag, Args&&... args)
  : VariantType(tag, std::forward<Args>(args)...) {}

  // For an empty variant this is zero.
  static consteval std::size_t GetMaximumTagPlusOne() {
    std::size_t maximum_tag_plus_one = 0;
    ((maximum_tag_plus_one = std::max(maximum_tag_plus_one, TaggedElements::kTag + 1)), ...);
    return maximum_tag_plus_one;
  }

  // This will initialise `output` to the correct type given a tag. If that tag is not part of the
  // tagged variant, this will be set to `TaggedVariantUnknownValue`.
  static inline bool TryGetDefaultVariantFromTag(std::size_t tag, VariantType& output) {
    static const std::array<Optional<VariantType>, GetMaximumTagPlusOne()> kDefaultVariantPerTag =
        []() {
          std::array<Optional<VariantType>, GetMaximumTagPlusOne()> array;
          ((array[TaggedElements::kTag] = typename TaggedElements::Type()), ...);
          return array;
        }();
    if (tag >= GetMaximumTagPlusOne() || !kDefaultVariantPerTag[tag]) {
      // This is not one of the tags. Set to `TaggedVariantUnknownValue` and return false.
      output = TaggedVariantUnknownValue{};
      return false;
    }

    // Return a default constructed value by matching on the default variant per tag.
    Match(*kDefaultVariantPerTag[tag],
          [&](const auto& value) { output = std::decay_t<decltype(value)>{}; });
    return true;
  }

  // Gets the tag of an index into the variant type.
  template <typename T>
  static consteval std::size_t GetTagOfType() {
    constexpr std::size_t variant_index = VariantIndex<VariantType, T>();
    return std::tuple_element_t<variant_index, TaggedElementsTuple>::kTag;
  }

  // Gets the tag given an index.
  static constexpr std::size_t GetTagOfVariantIndex(std::uint64_t index) {
    static const std::array<std::size_t, std::variant_size_v<VariantType>> kTagPerVariantElement =
        []() {
          std::array<std::size_t, std::variant_size_v<VariantType>> array;
          ((array[VariantIndex<VariantType, typename TaggedElements::Type>()] =
                TaggedElements::kTag),
           ...);
          return array;
        }();
    DEBUG_ASSERT(index < std::variant_size_v<VariantType>);
    return kTagPerVariantElement[index];
  }

  // Gets the tag of a specific instance of a variant.
  inline std::size_t GetTag() const {
    return GetTagOfVariantIndex(this->index());
  }

private:
  static consteval std::size_t CountInstancesOfTagIncludingTombstones(std::size_t tag) {
    std::size_t num_instances = 0;

    // Count the tombstones.
    std::apply(
        [&](auto... tombstone_tags) {
          (([&](auto tombstone_tag) {
             if (decltype(tombstone_tag)::value == tag) {
               num_instances++;
             }
           }(tombstone_tags)),
           ...);
        },
        typename TaggedTombstones::TagsTuple());

    // Count the tagged elements.
    (([&](auto tagged_element) {
       if (tagged_element.kTag == tag) {
         num_instances++;
       }
     }(TaggedElements{})),
     ...);

    return num_instances;
  }
};

// Add a type alias for a tagged variant with no tombstones.
template <typename... TaggedElements>
using TaggedVariant = TaggedVariantBase<TaggedTombstones<>, TaggedVariantUnknownValueTaggedElement,
                                        TaggedElements...>;

// Add a type alias for a tagged variant with tombstones.
template <typename TaggedTombstonesType, typename... TaggedElements>
using TaggedVariantWith =
    TaggedVariantBase<TaggedTombstonesType, TaggedVariantUnknownValueTaggedElement,
                      TaggedElements...>;

}  // namespace somnia

// Inherit the appropriate specialisations that std::variant has.
template <size_t Index, typename... VariantTypes>
struct std::variant_alternative<Index, somnia::TaggedVariantBase<VariantTypes...>>
: std::variant_alternative<Index,
                           typename somnia::TaggedVariantBase<VariantTypes...>::VariantType> {};

template <typename... VariantTypes>
struct std::variant_size<somnia::TaggedVariantBase<VariantTypes...>>
: std::variant_size<typename somnia::TaggedVariantBase<VariantTypes...>::VariantType> {};
