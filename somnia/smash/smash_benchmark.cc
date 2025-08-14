// Copyright (c) Improbable Worlds Ltd, All Rights Reserved
#include "somnia/smash/smash.h"
#include <benchmark/benchmark.h>
#include <openssl/bn.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>

using namespace somnia;

static void EmptyEncodeBenchmark(benchmark::State& state) {
  struct MyTest {
    auto CollectProperties() const {
      return smash::Properties();
    }
  };
  static_assert(smash::detail::SmashTypeTrait<MyTest>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_AT_COMPILE_TIME);

  // Create a value.
  MyTest value;

  for (auto _ : state) {
    // Encode the value.
    auto buffer = smash::SerialiseToBuffer(value);
    benchmark::DoNotOptimize(buffer);
  }
}
BENCHMARK(EmptyEncodeBenchmark);

static void EmptyDecodeBenchmark(benchmark::State& state) {
  struct MyTest {
    auto CollectProperties() const {
      return smash::Properties();
    }
  };
  static_assert(smash::detail::SmashTypeTrait<MyTest>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_AT_COMPILE_TIME);

  // Create a value.
  MyTest value;

  // Serialise it to a buffer.
  ByteSpanConst serialised_buffer = smash::SerialiseToBuffer(value);

  for (auto _ : state) {
    // Decode the value.
    MyTest decoded_value;
    bool result = smash::DeserialiseFromBuffer(serialised_buffer, decoded_value);
    benchmark::DoNotOptimize(result);
  }
}
BENCHMARK(EmptyDecodeBenchmark);

static void TrivialEncodeBenchmark(benchmark::State& state) {
  struct MyTest {
    std::uint32_t a;
    std::uint32_t b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };
  static_assert(smash::detail::SmashTypeTrait<MyTest>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_AT_COMPILE_TIME);

  // Create a value.
  MyTest value;
  value.a = 4;
  value.b = 11;

  for (auto _ : state) {
    // Encode the value.
    auto buffer = smash::SerialiseToBuffer(value);
    benchmark::DoNotOptimize(buffer);
  }
}
BENCHMARK(TrivialEncodeBenchmark);

static void TrivialDecodeBenchmark(benchmark::State& state) {
  struct MyTest {
    std::uint32_t a;
    std::uint32_t b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };
  static_assert(smash::detail::SmashTypeTrait<MyTest>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_AT_COMPILE_TIME);

  // Create a value.
  MyTest value;
  value.a = 4;
  value.b = 10;

  // Serialise it to a buffer.
  ByteSpanConst serialised_buffer = smash::SerialiseToBuffer(value);

  for (auto _ : state) {
    // Decode the value.
    MyTest decoded_value;
    bool result = smash::DeserialiseFromBuffer(serialised_buffer, decoded_value);
    ALLOW_UNUSED(result);
    benchmark::DoNotOptimize(decoded_value.a + decoded_value.b);
  }
}
BENCHMARK(TrivialDecodeBenchmark);

static void HashEncodeBenchmark(benchmark::State& state) {
  // Create a value.
  Hash value = RandomHash();

  for (auto _ : state) {
    // Encode the value.
    auto buffer = smash::SerialiseToBuffer(value);
    benchmark::DoNotOptimize(buffer);
  }
}
BENCHMARK(HashEncodeBenchmark);

static void HashDecodeBenchmark(benchmark::State& state) {
  // Create a value.
  Hash value = RandomHash();

  // Serialise it to a buffer.
  ByteSpanConst serialised_buffer = smash::SerialiseToBuffer(value);

  for (auto _ : state) {
    // Decode the value.
    Hash decoded_value;
    bool result = smash::DeserialiseFromBuffer(serialised_buffer, decoded_value);
    ALLOW_UNUSED(result);
    benchmark::DoNotOptimize(decoded_value);
  }
}
BENCHMARK(HashDecodeBenchmark);

static void ByteVectorEncodeBenchmark(benchmark::State& state) {
  // Create a value.
  std::vector<std::uint8_t> value = StringToBytes("hello this is a test");

  for (auto _ : state) {
    // Encode the value.
    auto buffer = smash::SerialiseToBuffer(value);
    benchmark::DoNotOptimize(buffer);
  }
}
BENCHMARK(ByteVectorEncodeBenchmark);

static void ByteVectorDecodeBenchmark(benchmark::State& state) {
  // Create a value.
  std::vector<std::uint8_t> value = StringToBytes("hello this is a test");

  // Serialise it to a buffer.
  ByteSpanConst serialised_buffer = smash::SerialiseToBuffer(value);

  std::vector<std::uint8_t> decoded_value;
  for (auto _ : state) {
    // Decode the value.
    bool result = smash::DeserialiseFromBuffer(serialised_buffer, decoded_value);
    ALLOW_UNUSED(result);
    benchmark::DoNotOptimize(decoded_value);
  }
}
BENCHMARK(ByteVectorDecodeBenchmark);

static void NestedEncodeBenchmark(benchmark::State& state) {
  struct InnerStruct {
    std::uint32_t a;
    std::uint32_t b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  struct OuterStruct {
    std::uint32_t a;
    InnerStruct b;

    auto CollectProperties() const {
      return smash::Properties(b, a);
    }
  };

  static_assert(smash::detail::SmashTypeTrait<OuterStruct>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_AT_COMPILE_TIME);

  // Create a value.
  OuterStruct value;
  value.a = 4;
  value.b.a = 10;
  value.b.b = 20;

  for (auto _ : state) {
    // Encode the value.
    auto buffer = smash::SerialiseToBuffer(value);
    benchmark::DoNotOptimize(buffer);
  }
}
BENCHMARK(NestedEncodeBenchmark);

static void NestedDecodeBenchmark(benchmark::State& state) {
  struct InnerStruct {
    std::uint32_t a;
    std::uint32_t b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  struct OuterStruct {
    std::uint32_t a;
    InnerStruct b;

    auto CollectProperties() const {
      return smash::Properties(b, a);
    }
  };

  static_assert(smash::detail::SmashTypeTrait<OuterStruct>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_AT_COMPILE_TIME);

  // Create a value.
  OuterStruct value;
  value.a = 4;
  value.b.a = 10;
  value.b.b = 20;

  // Serialise it to a buffer.
  ByteSpanConst serialised_buffer = smash::SerialiseToBuffer(value);

  for (auto _ : state) {
    // Decode the value.
    OuterStruct decoded_value;
    bool result = smash::DeserialiseFromBuffer(serialised_buffer, decoded_value);
    ALLOW_UNUSED(result);
    benchmark::DoNotOptimize(decoded_value);
  }
}
BENCHMARK(NestedDecodeBenchmark);

static void UpFrontEncodingBenchmark(benchmark::State& state) {
  struct MyTest {
    std::uint32_t a;
    std::string b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  static_assert(smash::detail::SmashTypeTrait<MyTest>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_UP_FRONT);

  // Create a value.
  MyTest value;
  value.a = 4;
  value.b = "hello";

  for (auto _ : state) {
    // Encode the value.
    auto buffer = smash::SerialiseToBuffer(value);
    benchmark::DoNotOptimize(buffer);
  }
}
BENCHMARK(UpFrontEncodingBenchmark);

static void UpFrontDecodingBenchmark(benchmark::State& state) {
  struct MyTest {
    std::uint32_t a;
    std::string b;

    auto CollectProperties() const {
      return smash::Properties(a, b);
    }
  };

  static_assert(smash::detail::SmashTypeTrait<MyTest>::kEncodedSizeStatus ==
                smash::detail::SizeStatus::KNOWN_UP_FRONT);

  // Create a value.
  MyTest value;
  value.a = 4;
  value.b = "hello";

  // Serialise it to a buffer.
  ByteSpanConst serialised_buffer = smash::SerialiseToBuffer(value);

  for (auto _ : state) {
    // Decode the value.
    MyTest decoded_value;
    bool result = smash::DeserialiseFromBuffer(serialised_buffer, decoded_value);
    ALLOW_UNUSED(result);
    benchmark::DoNotOptimize(decoded_value);
  }
}
BENCHMARK(UpFrontDecodingBenchmark);

static void PackedIntEncodingBenchmark(benchmark::State& state) {
  constexpr std::size_t NUM_PACKED_INTS = 128;

  // Deterministically generate seeds
  std::mt19937_64 generator(0);
  std::uniform_int_distribution<std::uint64_t> value_distribution{0xA000, 0xB000};

  // Create some values to encode.
  std::vector<std::uint64_t> values_to_encode;
  for (std::size_t i = 0; i < NUM_PACKED_INTS; i++) {
    values_to_encode.emplace_back(value_distribution(generator));
  }

  smash::detail::WireEncoder<smash::detail::DynamicWireEncoderStorage<>> encoder;
  smash::detail::WireEncoderCursor cursor;
  encoder.storage.Reset(cursor);
  encoder.storage.EnsureRemainingCapacity<false>(cursor, 1000);
  std::size_t next_value_index = 0;
  for (auto _ : state) {
    encoder.storage.Reset(cursor);
    encoder.WriteRuntimePackedInt<true>(cursor, values_to_encode[next_value_index]);
    benchmark::DoNotOptimize(encoder.storage.GetBuffer(cursor));
    next_value_index = (next_value_index + 1) % NUM_PACKED_INTS;
  }
}
BENCHMARK(PackedIntEncodingBenchmark);

static void PackedIntDecodingBenchmark(benchmark::State& state) {
  constexpr std::size_t NUM_PACKED_INTS = 1000;
  smash::detail::WireEncoder<smash::detail::DynamicWireEncoderStorage<>> encoder;
  smash::detail::WireEncoderCursor encoder_cursor;
  encoder.storage.Reset(encoder_cursor);
  std::vector<std::vector<std::uint8_t>> encoded_ints(NUM_PACKED_INTS);

  // Deterministically generate seeds
  std::mt19937_64 generator(0);
  std::uniform_int_distribution<std::uint64_t> distribution;

  for (int i = 0; i < NUM_PACKED_INTS; i++) {
    encoder.storage.Reset(encoder_cursor);
    auto value = GenerateNonRandomValue<std::uint64_t>(distribution(generator));
    value >>= 8;  // Value shouldn't be bigger 56 bits
    auto packed_int = smash::detail::PackedInt::EncodeValue(value);
    auto buffer = packed_int.GetBuffer();

    // Allocate more space, to not hit the decoder slow path.
    encoded_ints[i].resize(50);
    memcpy(&encoded_ints[i][0], &buffer[0], buffer.size());
  }

  std::size_t current_packed_int = 0;

  for (auto _ : state) {
    smash::detail::WireDecoder decoder(encoded_ints[current_packed_int]);
    smash::detail::WireDecoderCursor cursor;
    decoder.Reset(cursor);
    std::uint64_t value;
    decoder.ReadPackedInt(cursor, value);
    benchmark::DoNotOptimize(value);
    current_packed_int = (current_packed_int + 1) % NUM_PACKED_INTS;
  }
}
BENCHMARK(PackedIntDecodingBenchmark);

static void PackedIntSkipBenchmark(benchmark::State& state) {
  constexpr std::size_t NUM_PACKED_INTS = 1000;
  smash::detail::WireEncoder<smash::detail::DynamicWireEncoderStorage<>> encoder;
  smash::detail::WireEncoderCursor encoder_cursor;
  encoder.storage.Reset(encoder_cursor);
  std::vector<std::vector<std::uint8_t>> encoded_ints(NUM_PACKED_INTS);

  // Deterministically generate seeds
  std::mt19937_64 generator(0);
  std::uniform_int_distribution<std::uint64_t> distribution;

  for (int i = 0; i < NUM_PACKED_INTS; i++) {
    encoder.storage.Reset(encoder_cursor);
    auto value = GenerateNonRandomValue<std::uint64_t>(distribution(generator));
    value >>= 8;  // Value shouldn't be bigger 56 bits
    auto packed_int = smash::detail::PackedInt::EncodeValue(value);
    auto buffer = packed_int.GetBuffer();

    // Allocate more space, to not hit the decoder slow path.
    encoded_ints[i].resize(50);
    memcpy(&encoded_ints[i][0], &buffer[0], buffer.size());
  }

  std::size_t current_packed_int = 0;

  for (auto _ : state) {
    smash::detail::WireDecoder decoder(encoded_ints[current_packed_int]);
    smash::detail::WireDecoderCursor cursor;
    decoder.Reset(cursor);
    bool result = decoder.TrySkipPackedIntRuntime(cursor);
    benchmark::DoNotOptimize(result);
    current_packed_int = (current_packed_int + 1) % NUM_PACKED_INTS;
  }
}
BENCHMARK(PackedIntSkipBenchmark);

int main(int argc, char* argv[]) {
  ::benchmark::Initialize(&argc, argv);
  if (::benchmark::ReportUnrecognizedArguments(argc, argv)) {
    return 1;
  }
  ::benchmark::RunSpecifiedBenchmarks();
  return 0;
}