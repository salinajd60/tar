package(default_visibility = ["//visibility:public"])

# This is kept in its own cc_library so that it is only the build_version.cc which gets
# recompiled when the build version changes.
cc_library(
    name = "build_version",
    srcs = ["build_version.cc"],
    hdrs = ["build_version.h"],
    local_defines = ["SOMNIA_BUILD_VERSION=\\\"$(SOMNIA_BUILD_VERSION)\\\""],
)

cc_library(
    name = "lib",
    srcs = [
        "alt_bn128.cc",
        "base64.cc",
        "bignum.cc",
        "blake.cc",
        "blake_two.cc",
        "common.cc",
        "compression.cc",
        "hex_utils.cc",
        "int256.cc",
        "kzg4844.cc",
        "logging.cc",
        "memory_dump.cc",
        "metrics.cc",
        "mmap_buffer.cc",
        "random_access_file_reader.cc",
        "ripemd160.cc",
        "sha256.cc",
    ],
    hdrs = [
        "actor.h",
        "address.h",
        "alt_bn128.h",
        "background_task.h",
        "base64.h",
        "bignum.h",
        "bitset.h",
        "blake.h",
        "blake_two.h",
        "blocking_mpmc_queue.h",
        "bump_allocator.h",
        "checkpointed_map.h",
        "collections.h",
        "common.h",
        "common_basic.h",
        "compression.h",
        "dynamic_slab.h",
        "enum.h",
        "function_view.h",
        "hex_utils.h",
        "int256.h",
        "json.h",
        "json_encoding.h",
        "keccak.h",
        "kzg4844.h",
        "logging.h",
        "lru_cache.h",
        "massive_hash_map.h",
        "memory_dump.h",
        "metrics.h",
        "mmap_buffer.h",
        "ops.h",
        "optional.h",
        "random_access_file_reader.h",
        "result.h",
        "ring_buffer.h",
        "ripemd160.h",
        "rlp.h",
        "sha256.h",
        "tagged_variant.h",
        "traits.h",
        "type_safe_enum.h",
        "variant_match.h",
        "wyhash.h",
    ],
    implementation_deps = [
        "@com_github_jupp0r_prometheus_cpp//core",
        "@fast_hex",
        "@fp256",
        "@zstd",
    ],
    deps = [
        ":build_version",
        "//somnia/lib/antithesis",
        "@backward_cpp",
        "@blake2",
        "@blake3",
        "@c_kzg_4844",
        "@cli11",
        "@com_github_gflags_gflags//:gflags",
        "@com_google_absl//absl/base:endian",
        "@com_google_absl//absl/container:btree",
        "@com_google_absl//absl/container:flat_hash_map",
        "@com_google_absl//absl/container:flat_hash_set",
        "@com_google_absl//absl/container:inlined_vector",
        "@ethash",
        "@glaze",
        "@libff",
        "@libuv",
        "@magic_enum",
        "@moodycamel_concurrent_queue",
        "@readerwriterqueue",
        "@spdlog",
        "@tcmalloc//tcmalloc:malloc_extension",
        "@turbo_base64",
    ],
)

cc_test(
    name = "lib_test",
    srcs = [
        "checkpointed_map_test.cc",
        "int256_test.cc",
        "massive_hash_map_fuzzer.cc",
        "ops_test.cc",
        "result_test.cc",
        "ring_buffer_test.cc",
        "rlp_test.cc",
    ],
    data = [
        "@ethereum_tests//:rlp_tests",
    ],
    linkstatic = True,
    deps = [
        ":lib",
        "//somnia/smash",
        "//somnia/test:test_main",
        "@aleth_rlp",
    ],
)

cc_binary(
    name = "hash_benchmark",
    testonly = True,
    srcs = [
        "hash_benchmark.cc",
    ],
    deps = [
        ":lib",
        "@gbenchmark//:benchmark",
    ],
)

cc_binary(
    name = "int256_benchmark",
    testonly = True,
    srcs = [
        "int256_benchmark.cc",
    ],
    deps = [
        ":lib",
        "@gbenchmark//:benchmark",
    ],
)

cc_binary(
    name = "ops_benchmark",
    testonly = True,
    srcs = [
        "ops_benchmark.cc",
    ],
    deps = [
        ":lib",
        "//somnia/contracts",
        "@gbenchmark//:benchmark",
    ],
)

filegroup(
    name = "lib_headers",
    srcs = glob(["*.h"]),
)
