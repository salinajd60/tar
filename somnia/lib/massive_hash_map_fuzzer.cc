#include "fuzztest/fuzztest.h"
#include "somnia/lib/massive_hash_map.h"

#include <gtest/gtest.h>

using namespace somnia;

// Use a standard 8-byte key with a small range to encourage overlapping keys.
using Key = std::uint64_t;
static constexpr Key kMaxKey = 30;
static inline auto KeyDomain = fuzztest::InRange<Key>(0, kMaxKey);

// Use a heap allocated value to test the construction and destruction.
using Value = std::string;
static inline auto ValueDomain = fuzztest::Arbitrary<Value>();

// These are the operations that the fuzzer can run.
struct GetOp {
  Key key;
};
static inline auto GetOpDomain = fuzztest::StructOf<GetOp>(KeyDomain);

struct SetOp {
  Key key;
  Value value;
};
static inline auto SetOpDomain = fuzztest::StructOf<SetOp>(KeyDomain, ValueDomain);

struct RemoveOp {
  Key key;
};
static inline auto RemoveOpDomain = fuzztest::StructOf<RemoveOp>(KeyDomain);

struct PrefetchOp {
  Key key;
};
static inline auto PrefetchOpDomain = fuzztest::StructOf<PrefetchOp>(KeyDomain);

struct ClearOp {};
static inline auto ClearOpDomain = fuzztest::StructOf<ClearOp>();

struct ReserveOp {
  std::size_t size;
};
static inline auto ReserveOpDomain =
    fuzztest::StructOf<ReserveOp>(fuzztest::InRange<std::size_t>(0, 1000));

using Op = std::variant<GetOp, SetOp, RemoveOp, PrefetchOp, ClearOp, ReserveOp>;
static inline auto OpDomain = fuzztest::VariantOf<Op>(
    GetOpDomain, SetOpDomain, RemoveOpDomain, PrefetchOpDomain, ClearOpDomain, ReserveOpDomain);

// We then run the ops over a MassiveHashMap and a baseline map.
void RunOp(const GetOp& op, MassiveHashMap<Key, Value>& map,
           std::unordered_map<Key, Value>& baseline) {
  // Read the value from our map.
  auto it = map.find(op.key);
  Optional<const Value&> map_value;
  if (it != map.end()) {
    map_value.emplace(it->value);
  }

  // Read the value from the baseline.
  Optional<const Value&> baseline_value;
  if (baseline.contains(op.key)) {
    baseline_value = baseline.at(op.key);
  }

  // These must be identical.
  RELEASE_ASSERT(map_value == baseline_value);
}

void RunOp(const SetOp& op, MassiveHashMap<Key, Value>& map,
           std::unordered_map<Key, Value>& baseline) {
  // Set the value in both our map and the baseline.
  map.insert(op.key, op.value);
  baseline[op.key] = op.value;
}

void RunOp(const RemoveOp& op, MassiveHashMap<Key, Value>& map,
           std::unordered_map<Key, Value>& baseline) {
  // Remove the key from both our map and the baseline.
  map.erase(op.key);
  baseline.erase(op.key);
}

void RunOp(const PrefetchOp& op, MassiveHashMap<Key, Value>& map, std::unordered_map<Key, Value>&) {
  // Prefetch the value in our map.
  map.prefetch(op.key);
}

void RunOp(const ClearOp&, MassiveHashMap<Key, Value>& map,
           std::unordered_map<Key, Value>& baseline) {
  // Clear both maps.
  map.clear();
  baseline.clear();
}

void RunOp(const ReserveOp& op, MassiveHashMap<Key, Value>& map,
           std::unordered_map<Key, Value>& baseline) {
  // Reserve in both maps.
  map.reserve(op.size);
  baseline.reserve(op.size);
}

void MassiveHashMapFuzzer(wyhash::Salt salt, std::size_t load_factor, const std::vector<Op>& ops) {
  // Create the map.
  MassiveHashMap<Key, Value> map{salt, load_factor};

  // And create the baseline map.
  std::unordered_map<Key, Value> baseline;

  // Then run the ops.
  for (const Op& o : ops) {
    Match(o, [&](const auto& op) { RunOp(op, map, baseline); });
  }

  // And make sure the maps are identical at the end.
  std::unordered_map<Key, Value> final_result;
  for (const auto& [key, value] : map) {
    final_result.emplace(key, value);
  }
  RELEASE_ASSERT(final_result == baseline);
}

FUZZ_TEST(MassiveHashMapTest, MassiveHashMapFuzzer)
    .WithDomains(fuzztest::Arbitrary<wyhash::Salt>(), fuzztest::InRange<std::size_t>(1, 10),
                 fuzztest::VectorOf(OpDomain));