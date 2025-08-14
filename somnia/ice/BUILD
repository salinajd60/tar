load("//tools/build_rules:embed_binary.bzl", "embed_binary")

package(default_visibility = ["//visibility:public"])

cc_library(
    name = "ice_parameters",
    hdrs = [
        "parameters.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

# This embeds the non-deterministic pre-sink cache miss overrides. See `IcePreSinkCacheMissManager` for details.
embed_binary(
    name = "ice_pre_sink_cache_miss_results",
    src = "ice_pre_sink_cache_miss_results.bin",
    symbol_name = "ice_pre_sink_cache_miss_results",
)

cc_library(
    name = "ice",
    srcs = [
        "ice_background_worker.cc",
        ":ice_pre_sink_cache_miss_results",
    ],
    hdrs = [
        "bloom_filter.h",
        "common.h",
        "ice.h",
        "ice.impl.h",
        "ice_background_worker.h",
        "ice_database_state.h",
        "ice_database_state.impl.h",
        "ice_debug_recorder.h",
        "ice_group.h",
        "ice_handle.h",
        "ice_historical_reader.h",
        "ice_implementation.h",
        "ice_local_immutable_block_cache.h",
        "ice_modifier.h",
        "ice_recording.h",
        "ice_simulator.h",
        "immutable_block.h",
        "immutable_block.impl.h",
        "immutable_block_merger.h",
        "linear_regression.h",
        "lru_cache.h",
        "lru_cache.impl.h",
        "sparse_vector.h",
    ],
    deps = [
        ":ice_parameters",
        ":resource_manager",
        "//somnia/lib",
        "//somnia/smash",
        "//somnia/storage",
        "@libuv",
    ],
)

cc_library(
    name = "resource_manager",
    hdrs = [
        "resource_manager.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_test(
    name = "ice_test",
    srcs = [
        "ice_test.cc",
        "sparse_vector_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":ice",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "ice_fuzzer",
    srcs = [
        "ice_fuzzer.cc",
    ],
    linkstatic = True,
    deps = [
        ":ice",
        "//somnia/test:test_main",
    ],
)

cc_binary(
    name = "ice_benchmark",
    testonly = True,
    srcs = [
        "ice_benchmark.cc",
    ],
    deps = [
        ":ice",
        "//somnia/state",
        "//somnia/test:common",
        "@gbenchmark//:benchmark",
    ],
)

filegroup(
    name = "resource_manager_header",
    srcs = glob(["resource_manager.h"]),
)
