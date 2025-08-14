package(default_visibility = ["//visibility:public"])

cc_library(
    name = "crypto",
    srcs = [
        "bls.cc",
        "crypto.cc",
        "ecdsa.cc",
    ],
    hdrs = [
        "bls.h",
        "crypto.h",
        "ecdsa.h",
        "merkle_tree.h",
    ],
    implementation_deps = [
        "@bls_signatures",
        "@blst",
        "@secp256k1",
    ],
    deps = [
        "//somnia/lib",
        "//somnia/smash",
    ],
)

cc_test(
    name = "crypto_test",
    srcs = [
        "bls_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":crypto",
        "//somnia/test:test_main",
    ],
)

cc_binary(
    name = "crypto_benchmark",
    testonly = True,
    srcs = [
        "crypto_benchmark.cc",
    ],
    deps = [
        ":crypto",
        "@gbenchmark//:benchmark",
    ],
)
