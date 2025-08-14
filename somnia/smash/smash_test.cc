#include "somnia/smash/smash.h"

#include "somnia/lib/common.h"
#include "somnia/lib/hex_utils.h"
#include "somnia/test/common.h"

#include "fuzztest/fuzztest.h"
#include <gmock/gmock-matchers.h>
#include <gtest/gtest.h>
#include <span>

using namespace somnia;

struct TrivialStruct {
  std::uint64_t a = 10;
  std::string b = "hello";

  auto CollectProperties() const {
    return smash::Properties(a, b);
  }

  bool operator==(const TrivialStruct&) const = default;
};

struct FixedStruct {
  std::uint64_t a = 5;
  std::vector<std::uint8_t> b = {1, 2, 3};

  auto CollectFixedProperties() const {
    return smash::FixedProperties(a, b);
  }

  bool operator==(const FixedStruct&) const = default;
};

struct AllTypesStruct {
  std::uint32_t integral = 10;
  float floating_point = 1.23;
  std::string string = "hello";
  Optional<std::uint64_t> empty_optional;
  Optional<std::string> full_optional = "test";
  std::tuple<std::uint32_t, std::string, std::uint64_t> tuple = {1, "hello", 2};
  std::pair<std::uint64_t, std::string> pair = {1, "hello"};
  std::vector<std::uint64_t> vector_of_ints = {1, 2};
  std::vector<std::string> vector_of_strings = {"one", "two"};
  TrivialStruct nested_struct;
  std::vector<TrivialStruct> vector_of_nested_structs = {TrivialStruct(), TrivialStruct()};
  UnorderedMap<std::uint32_t, std::string> unordered_map = {{1, "hello"}, {2, "test"}};
  OrderedMap<std::uint32_t, TrivialStruct> ordered_map = {{1, {}}, {2, {}}};
  UnorderedSet<std::uint32_t> unordered_set = {5, 6};
  OrderedSet<std::string> ordered_set = {"one", "two"};
  Hash hash = NonRandomHash(1);
  Bitset bitset{123};
  DynamicSlab<std::uint8_t> byte_slab = []() {
    DynamicSlab<std::uint8_t> slab;
    slab.resize(MallocDynamicSlabAllocator(), 100);
    return slab;
  }();
  DynamicSlab<std::string> value_slab = []() {
    DynamicSlab<std::string> slab;
    slab.resize(MallocDynamicSlabAllocator(), 10, "test_string_asasdsafsdfdsfsddfds");
    return slab;
  }();
  TaggedVariantWith<TaggedTombstones<2>, TaggedElement<int, 1>, TaggedElement<std::string, 3>>
      variant = "hello";
  FixedStruct fixed_struct;

  auto CollectProperties() const {
    return smash::Properties(integral, floating_point, string, empty_optional, full_optional, tuple,
                             pair, vector_of_ints, vector_of_strings, nested_struct,
                             vector_of_nested_structs, unordered_map, ordered_map, unordered_set,
                             ordered_set, hash, bitset, byte_slab, value_slab, variant,
                             fixed_struct);
  }

  bool operator==(const AllTypesStruct&) const = default;
};

struct AllCanonicalTypesStruct {
  std::uint32_t integral = 10;
  std::string string = "hello";
  Optional<std::uint64_t> empty_optional;
  Optional<std::string> full_optional = "test";
  std::tuple<std::uint32_t, std::string, std::uint64_t> tuple = {1, "hello", 2};
  std::pair<std::uint64_t, std::string> pair = {1, "hello"};
  std::vector<std::uint64_t> vector_of_ints = {1, 2};
  std::vector<std::string> vector_of_strings = {"one", "two"};
  std::vector<FixedStruct> vector_of_nested_structs = {FixedStruct(), FixedStruct()};
  Hash hash = NonRandomHash(1);
  DynamicSlab<std::uint8_t> byte_slab = []() {
    DynamicSlab<std::uint8_t> slab;
    slab.resize(MallocDynamicSlabAllocator(), 100);
    return slab;
  }();
  DynamicSlab<std::string> value_slab = []() {
    DynamicSlab<std::string> slab;
    slab.resize(MallocDynamicSlabAllocator(), 10, "test_string_asasdsafsdfdsfsddfds");
    return slab;
  }();
  FixedStruct fixed_struct;

  auto CollectFixedProperties() const {
    return smash::FixedProperties(integral, string, empty_optional, full_optional, tuple, pair,
                                  vector_of_ints, vector_of_strings, vector_of_nested_structs, hash,
                                  byte_slab, value_slab, fixed_struct);
  }

  bool operator==(const AllCanonicalTypesStruct&) const = default;
};

static_assert(smash::detail::SmashTypeTrait<AllCanonicalTypesStruct>::kIsCanonical);

TEST(SmashTest, TrivialType) {
  struct MyTest {
    std::uint32_t a;
    std::uint32_t b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  // Create a value.
  MyTest value;
  value.a = 4;
  value.b = 10;

  // Encode the value.
  ByteSpanConst serialised = smash::SerialiseToBuffer(value);
  spdlog::info("encoded V1: {}", BytesToHex(serialised));

  // Decode the value.
  MyTest decoded_value;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised, decoded_value));
  ASSERT_EQ(decoded_value.a, 4);
  ASSERT_EQ(decoded_value.b, 10);
}

TEST(SmashTest, SingleType) {
  struct MyTest {
    std::uint32_t a;
    std::string b;
    std::uint32_t c;

    auto CollectProperties() const {
      return smash::Properties(a, b, c);
    }
  };

  // Create a value.
  MyTest value;
  value.a = 4;
  value.b = "hello";
  value.c = 10;

  // Encode the value.
  ByteSpanConst serialised = smash::SerialiseToBuffer(value);
  spdlog::info("encoded V1: {}", BytesToHex(serialised));

  // Decode the value.
  MyTest decoded_value;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised, decoded_value));
  ASSERT_EQ(decoded_value.a, 4);
  ASSERT_EQ(decoded_value.b, "hello");
  ASSERT_EQ(decoded_value.c, 10);
}

TEST(SmashTest, SingleTypeChangingVersions) {
  struct MyTestV1 {
    std::uint64_t a;
    std::string b;
    std::uint32_t c;

    auto CollectProperties() const {
      return smash::Properties(a, b, c);
    }
  };

  struct MyTestV2 {
    std::uint64_t a;
    std::uint32_t c;
    std::string d = "dog";

    auto CollectProperties() const {
      return smash::Properties(a, smash::Tombstone<std::string>(), c, d);
    }
  };

  // Create a V1 version of the value.
  MyTestV1 value;
  value.a = 4;
  value.b = "cat";
  value.c = 10;

  // Encode the value as a V1.
  ByteSpanConst serialised_v1 = smash::SerialiseToBuffer(value);
  spdlog::info("encoded V1: {}", BytesToHex(serialised_v1));

  // Decode the value as a V2 version.
  MyTestV2 decoded_value_v2;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v1, decoded_value_v2));
  ASSERT_EQ(decoded_value_v2.a, 4);
  ASSERT_EQ(decoded_value_v2.c, 10);
  ASSERT_EQ(decoded_value_v2.d, "dog");

  // Then encode the version as a V2.
  ByteSpanConst serialised_v2 = smash::SerialiseToBuffer(decoded_value_v2);
  spdlog::info("encoded V2: {}", BytesToHex(serialised_v2));

  // And decode the value as a V1.
  MyTestV1 decoded_value_v1;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v2, decoded_value_v1));
  ASSERT_EQ(decoded_value_v1.a, 4);
  ASSERT_EQ(decoded_value_v1.b, "");
  ASSERT_EQ(decoded_value_v1.c, 10);

  // The encoded sizes should match as its the same amount of payload in each version (just
  // different properties).
  ASSERT_EQ(serialised_v1.size(), serialised_v2.size());
}

TEST(SmashTest, NestedStruct) {
  struct InnerStruct {
    std::uint64_t a;
    std::string b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  struct OuterStruct {
    std::uint64_t a;
    InnerStruct b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  // Create a value.
  OuterStruct value;
  value.a = 4;
  value.b.a = 6;
  value.b.b = "hello";

  // Encode the value.
  ByteSpanConst serialised = smash::SerialiseToBuffer(value);
  spdlog::info("encoded: {}", BytesToHex(serialised));

  // Then decode the value.
  OuterStruct decoded_value;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised, decoded_value));
  ASSERT_EQ(decoded_value.a, 4);
  ASSERT_EQ(decoded_value.b.a, 6);
  ASSERT_EQ(decoded_value.b.b, "hello");
}

TEST(SmashTest, NestedStructChangingVersions) {
  struct InnerStructV1 {
    std::uint64_t a = 0;
    std::uint64_t b = 0;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  struct OuterStructV1 {
    std::uint64_t a = 0;
    InnerStructV1 b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  struct InnerStructV2 {
    std::uint64_t a = 0;
    std::uint64_t b = 0;
    std::uint64_t c = 0;

    auto CollectProperties() const {
      return smash::Properties(a, b, c);
    }
  };

  struct OuterStructV2 {
    std::uint64_t a = 0;
    InnerStructV2 b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  // Create a V1 version of the value.
  OuterStructV1 value;
  value.a = 4;
  value.b.a = 6;
  value.b.b = 10;

  // Encode the value as a V1.
  ByteSpanConst serialised_v1 = smash::SerialiseToBuffer(value);
  spdlog::info("encoded V1: {}", BytesToHex(serialised_v1));

  // Decode the value as a V2 version.
  OuterStructV2 decoded_value_v2;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v1, decoded_value_v2));
  ASSERT_EQ(decoded_value_v2.a, 4);
  ASSERT_EQ(decoded_value_v2.b.a, 6);
  ASSERT_EQ(decoded_value_v2.b.b, 10);
  ASSERT_EQ(decoded_value_v2.b.c, 0);

  // Then encode the version as a V2.
  ByteSpanConst serialised_v2 = smash::SerialiseToBuffer(decoded_value_v2);
  spdlog::info("encoded V2: {}", BytesToHex(serialised_v2));

  // And decode the value as a V1.
  OuterStructV1 decoded_value_v1;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v2, decoded_value_v1));
  ASSERT_EQ(decoded_value_v1.a, 4);
  ASSERT_EQ(decoded_value_v1.b.a, 6);
  ASSERT_EQ(decoded_value_v1.b.b, 10);
}

TEST(SmashTest, DifferentTypes) {
  // Create the default value.
  AllTypesStruct value;

  // Encode the value.
  ByteSpanConst serialised = smash::SerialiseToBuffer(value);
  spdlog::info("encoded: {}", BytesToHex(serialised));

  // Decode the value.
  AllTypesStruct decoded_value;
  ASSERT_EQ(value, decoded_value);
}

TEST(SmashTest, Variant) {
  // Create a tagged variant.
  using MyVariant =
      TaggedVariantWith<TaggedTombstones<2>, TaggedElement<int, 1>, TaggedElement<std::string, 3>>;

  // Create a value.
  MyVariant value = "hello";
  ASSERT_EQ(value.index(), 2);
  ASSERT_EQ(value.GetTag(), 3);

  // Encode the value.
  ByteSpanConst serialised = smash::SerialiseToBuffer(value);
  spdlog::info("encoded: {}", BytesToHex(serialised));

  // Then decode the value.
  MyVariant decoded_value;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised, decoded_value));
  ASSERT_EQ(decoded_value.index(), 2);
  ASSERT_EQ(decoded_value.GetTag(), 3);
  ASSERT_EQ(std::get<std::string>(decoded_value), "hello");

  // Then create a V2 version with a new tag, and string removed, and elements reordered.
  using MyVariantV2 = TaggedVariant<TaggedElement<std::uint64_t, 6>, TaggedElement<int, 1>>;

  // Try and decode the V1 into the V2. This should successfully decode into a
  // `TaggedVariantUnknownValue` as tag 3 has been removed.
  MyVariantV2 decoded_v2;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised, decoded_v2));
  ASSERT_TRUE(std::holds_alternative<TaggedVariantUnknownValue>(decoded_v2));

  // Then encode a V2 int.
  MyVariantV2 value_v2 = static_cast<int>(5);
  ByteSpanConst serialised_v2 = smash::SerialiseToBuffer(value_v2);
  spdlog::info("encoded V2: {}", BytesToHex(serialised_v2));

  // And decode that as a V1.
  MyVariant decoded_v1;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v2, decoded_v1));
  ASSERT_EQ(decoded_v1.index(), 1);
  ASSERT_EQ(decoded_v1.GetTag(), 1);
  ASSERT_EQ(std::get<int>(decoded_v1), 5);

  // Encode a value which has been set to `TaggedVariantUnknownValue`. This is not intended
  // behaviour but can be done.
  MyVariant value_v3 = TaggedVariantUnknownValue{};
  ByteSpanConst serialised_v3 = smash::SerialiseToBuffer(value_v3);
  spdlog::info("encoded V3: {}", BytesToHex(serialised_v3));

  // And decode that as a V2.
  MyVariantV2 decoded_v3;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v3, decoded_v3));
  ASSERT_TRUE(std::holds_alternative<TaggedVariantUnknownValue>(decoded_v3));
}

TEST(SmashTest, VersionedPropertySet) {
  // Create a version enum.
  enum class MyValueVersion { HARD_FORK_0, HARD_FORK_1 };

  // Create two versions of a struct, each with an added defaulted value.
  struct MyValueV1 {
    std::uint64_t a = 7;

    auto CollectProperties() const {
      return smash::Properties(a);
    }

    static consteval std::uint64_t GetSmashPropertySetPrefixSizeForPrefixVersion(MyValueVersion) {
      return 1;
    }
  };
  struct MyValueV2 {
    std::uint64_t a = 7;
    std::string b = "default";

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }

    static consteval std::uint64_t
    GetSmashPropertySetPrefixSizeForPrefixVersion(MyValueVersion version) {
      switch (version) {
      case MyValueVersion::HARD_FORK_0:
        return 1;
      case MyValueVersion::HARD_FORK_1:
        return 2;
      }
    }
  };

  // Then create an "old" value, and represent the same value in the "new" value.
  MyValueV1 old_value;
  old_value.a = 5;
  MyValueV2 new_value;
  new_value.a = 5;

  // Encode both types with the first version.
  smash::PrefixVersionedSmashEncoder old_encoder{std::make_tuple(MyValueVersion::HARD_FORK_0)};
  old_encoder.Write(old_value);
  spdlog::info("encoded: {}", old_encoder.GetBuffer());
  smash::PrefixVersionedSmashEncoder new_encoder{std::make_tuple(MyValueVersion::HARD_FORK_0)};
  new_encoder.Write(new_value);

  // And expect the serialised format to be identical.
  ASSERT_BYTES_EQ(old_encoder.GetBuffer(), new_encoder.GetBuffer());

  // Make sure both formats are deserialisable into both types.
  smash::DeserialiseFromBufferChecked<MyValueV1>(old_encoder.GetBuffer());
  smash::DeserialiseFromBufferChecked<MyValueV2>(old_encoder.GetBuffer());
  smash::DeserialiseFromBufferChecked<MyValueV1>(new_encoder.GetBuffer());
  smash::DeserialiseFromBufferChecked<MyValueV2>(new_encoder.GetBuffer());
}

TEST(SmashTest, StructTombstone) {
  struct InnerType {
    std::uint64_t a = 7;
    std::string b = "default";

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  struct OuterTypeV1 {
    std::uint64_t a;
    InnerType b;
    std::uint32_t c;

    auto CollectProperties() const {
      return smash::Properties(a, b, c);
    }
  };

  struct OuterTypeV2 {
    std::uint64_t a;
    std::uint32_t c;

    auto CollectProperties() const {
      return smash::Properties(a, smash::Tombstone<smash::TombstonedStruct>(), c);
    }
  };

  // Create a V1 version of the value.
  OuterTypeV1 value;
  value.a = 4;
  value.b.a = 5;
  value.b.b = "cat";
  value.c = 10;

  // Encode the value as a V1.
  ByteSpanConst serialised_v1 = smash::SerialiseToBuffer(value);
  spdlog::info("encoded V1: {}", BytesToHex(serialised_v1));

  // Decode the value as a V2 version.
  OuterTypeV2 decoded_value_v2;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v1, decoded_value_v2));
  ASSERT_EQ(decoded_value_v2.a, 4);
  ASSERT_EQ(decoded_value_v2.c, 10);

  // Then encode the version as a V2.
  ByteSpanConst serialised_v2 = smash::SerialiseToBuffer(decoded_value_v2);
  spdlog::info("encoded V2: {}", BytesToHex(serialised_v2));

  // And decode the value as a V1.
  OuterTypeV1 decoded_value_v1;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised_v2, decoded_value_v1));
  ASSERT_EQ(decoded_value_v1.a, 4);
  ASSERT_EQ(decoded_value_v1.b.a, 7);
  ASSERT_EQ(decoded_value_v1.b.b, "default");
  ASSERT_EQ(decoded_value_v1.c, 10);
}

TEST(SmashTest, PackedInt) {
  std::vector<std::uint64_t> test_cases = {42, 0x1234, (1ull << 56) - 1, 0};
  for (std::size_t i = 0; i < 64; i++) {
    std::uint64_t value = (1ull << i) - 1;
    if (value <= smash::detail::PackedInt::kMaxEncodableValue) {
      test_cases.emplace_back(value);
    }
  }

  for (auto test_case : test_cases) {
    auto packed_int = smash::detail::PackedInt::EncodeValue(test_case);
    smash::detail::WireDecoder decoder{packed_int.GetBuffer()};
    smash::detail::WireDecoderCursor cursor;
    decoder.Reset(cursor);
    std::uint64_t output;
    ASSERT_TRUE(decoder.ReadPackedInt(cursor, output));
    ASSERT_EQ(test_case, output);
  }

  // Insert junk data after each encoded packed int, to test whether the decoder correctly stops at
  // the end of the encoded packed int.
  std::mt19937_64 generator(0);
  std::uniform_int_distribution<std::uint64_t> distribution;
  for (auto test_case : test_cases) {
    auto packed_int = smash::detail::PackedInt::EncodeValue(test_case);
    auto packed_int_buffer = packed_int.GetBuffer();
    std::vector<std::uint8_t> buffer(packed_int_buffer.size());
    memcpy(&buffer[0], &packed_int_buffer[0], buffer.size());

    // Insert junk data after each packed int
    for (int i = 0; i < 7; i++) {
      buffer.emplace_back(GenerateNonRandomValue<std::uint64_t>(distribution(generator)));
    }

    smash::detail::WireDecoder decoder{buffer};
    smash::detail::WireDecoderCursor cursor;
    decoder.Reset(cursor);
    std::uint64_t output;
    ASSERT_TRUE(decoder.ReadPackedInt(cursor, output));
    ASSERT_EQ(test_case, output);
  }
}

TEST(SmashTest, PackedIntFail) {
  // Check that packed int decoding fails as expected when it runs out of bytes whilst reading a
  // packed int.
  std::vector<std::uint8_t> encoded_packed_int = {0b1000000, 0xff, 0xff};

  smash::detail::WireDecoder decoder{encoded_packed_int};
  smash::detail::WireDecoderCursor cursor;
  decoder.Reset(cursor);

  std::uint64_t output;
  ASSERT_FALSE(decoder.ReadPackedInt(cursor, output));
}

// The backward compatibility tests check that if we changed the encoding/decoding of a type we
// should still be able to decode the old encoding.
TEST(SmashTest, BackwardCompatibility_String) {
  // std::string value = "hello";
  // ByteSpanConst serialised_origin = smash::SerialiseToBuffer(value);
  // spdlog::info("encoded: {}", BytesToHex(serialised_origin));

  std::vector<uint8_t> encoded_string = HexToBytes("0x0500000068656c6c6f");

  // Decode the string.
  std::string output;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(encoded_string, output));
  ASSERT_EQ(output, "hello");
}

TEST(SmashTest, BackwardCompatibility_AllTypes) {
  // AllTypesStruct value;
  // ByteSpanConst serialised_origin = smash::SerialiseToBuffer(value);
  // spdlog::info("encoded: {}", BytesToHex(serialised_origin));

  std::vector<uint8_t> serialised = HexToBytes(
      "0xfcff3f660c0a000000a4709d3f0500000068656c6c6f00010400000074657374010000000500000068656c6c6f"
      "020000000000000001000000000000000500000068656c6c6f020000000100000000000000020000000000000002"
      "000000030000006f6e650300000074776f07230a000000000000000500000068656c6c6f0200000007230a000000"
      "000000000500000068656c6c6f07230a000000000000000500000068656c6c6f0200000002000000040000007465"
      "7374010000000500000068656c6c6f020000000100000007230a000000000000000500000068656c6c6f02000000"
      "07230a000000000000000500000068656c6c6f02000000050000000600000002000000030000006f6e6503000000"
      "74776f25eb8c48ff89cb854fc09081cc47edfc8619b214fe6592d48bfcea9c9d8e32447b00000000000000000000"
      "00000000000000000064000000000000000000000000000000000000000000000000000000000000000000000000"
      "00000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
      "0000000000000000000000000000000000000000000a00000020000000746573745f737472696e675f6173617364"
      "73616673646664736673646466647320000000746573745f737472696e675f617361736473616673646664736673"
      "646466647320000000746573745f737472696e675f61736173647361667364666473667364646664732000000074"
      "6573745f737472696e675f617361736473616673646664736673646466647320000000746573745f737472696e67"
      "5f617361736473616673646664736673646466647320000000746573745f737472696e675f617361736473616673"
      "646664736673646466647320000000746573745f737472696e675f61736173647361667364666473667364646664"
      "7320000000746573745f737472696e675f617361736473616673646664736673646466647320000000746573745f"
      "737472696e675f617361736473616673646664736673646466647320000000746573745f737472696e675f617361"
      "7364736166736466647366736464666473");

  AllTypesStruct decoded_value;
  ASSERT_TRUE(smash::DeserialiseFromBuffer(serialised, decoded_value));

  ASSERT_EQ(decoded_value, AllTypesStruct{});
}

TEST(SmashTest, HashedProperties) {
  // Create some hashable values of all sorts of different types.
  AllTypesStruct values;

  // Hash combine all of the canonical values in that struct.
  Hash combined_hash = smash::HashCombine(
      values.integral, values.string, values.empty_optional, values.full_optional, values.tuple,
      values.pair, values.vector_of_ints, values.vector_of_strings, values.hash, values.byte_slab,
      values.value_slab, values.fixed_struct);

  // And also hash them all as a message.
  Hash message_hash = smash::HashMessage<"smash_potato">(
      values.integral, values.string, values.empty_optional, values.full_optional, values.tuple,
      values.pair, values.vector_of_ints, values.vector_of_strings, values.hash, values.byte_slab,
      values.value_slab, values.fixed_struct);

  // And make sure this is permanently consistent, i.e. the format never changes.
  ASSERT_EQ(combined_hash,
            HexToArray<Hash>("0xaaa9f1e0ad7cec9586dc676d69ca342c35a4d5b7188ec98cb4730ec73c98094a"));
  ASSERT_EQ(message_hash,
            HexToArray<Hash>("0x870de37ef34c7a82a47e2b85de33f27026ca7b7f07700bc9c2889ff27135890c"));
}

TEST(SmashTest, UnknownPropertySetDifferentEncodedSizes) {
  // Create a property set which has an unknown size.
  struct UnknownSizeType {
    std::vector<std::string> values;

    auto CollectProperties() const {
      return smash::Properties(values);
    }

    bool operator==(const UnknownSizeType&) const = default;
  };

  {
    // Encode a small version.
    UnknownSizeType small_value{{"hello"}};
    auto small_serialised = smash::SerialiseToVector(small_value);
    ASSERT_EQ(smash::DeserialiseFromBufferChecked<UnknownSizeType>(small_serialised), small_value);
  }

  {
    // Then encode a large version, which will predict a smaller encoded size and have to correct
    // it.
    UnknownSizeType large_value;
    large_value.values.resize(10000, "hello");
    auto large_serialised = smash::SerialiseToVector(large_value);
    ASSERT_EQ(smash::DeserialiseFromBufferChecked<UnknownSizeType>(large_serialised), large_value);
  }

  {
    // Then encode a small version again, which will predict a larger size and have to correct.
    UnknownSizeType small_value{{"hello"}};
    auto small_serialised = smash::SerialiseToVector(small_value);
    ASSERT_EQ(smash::DeserialiseFromBufferChecked<UnknownSizeType>(small_serialised), small_value);
  }
}

template <typename TypeToFuzz>
struct SmashFuzzer {
  void RunFuzzer(const std::vector<std::uint8_t>& buffer) {
    // Create a decoder.
    smash::SmashDecoder decoder{buffer};

    // Decode a `TypeToFuzz`.
    TypeToFuzz decoded;
    bool success = decoder.TryRead(decoded);

    // Make sure the docoder didn't overrun.
    ASSERT_LE(decoder.BytesRead(), buffer.size());

    if (success && decoder.BytesRead() == buffer.size() &&
        smash::detail::SmashTypeTrait<TypeToFuzz>::kIsCanonical) {
      // This decode was successful, was fully consumed, and the type is canonical. This means it
      // must encode back into an identical format (note canonical implies this, not the other way
      // around).
      ASSERT_EQ(buffer, smash::SerialiseToVector(decoded));
    }
  }
};

// We define the fuzzer with a seed of a serialised instance of that type.
#define ADD_FUZZER_FOR_TYPE(FuzzerName, Type, SeedValue) \
  struct FuzzerName : SmashFuzzer<Type> {};              \
  FUZZ_TEST_F(FuzzerName, RunFuzzer).WithSeeds({smash::SerialiseToVector(Type{SeedValue})});

ADD_FUZZER_FOR_TYPE(AllTypesStructFuzzer, AllTypesStruct, AllTypesStruct{});
ADD_FUZZER_FOR_TYPE(AllCanonicalTypesStructFuzzer, AllCanonicalTypesStruct,
                    AllCanonicalTypesStruct{});
ADD_FUZZER_FOR_TYPE(StringFuzzer, std::string, "hello");
ADD_FUZZER_FOR_TYPE(VectorFuzzer, std::vector<TrivialStruct>, {});
ADD_FUZZER_FOR_TYPE(TrivialTypeFuzzer, TrivialStruct, TrivialStruct{});
ADD_FUZZER_FOR_TYPE(FloatFuzzer, float, 1234.1);
ADD_FUZZER_FOR_TYPE(HashFuzzer, Hash, NonRandomHash(1));
