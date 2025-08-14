package(default_visibility = ["//visibility:public"])

cc_library(
    name = "smash",
    hdrs = [
        "property.h",
        "smash.h",
        "type_traits.h",
        "wire_encoding.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_test(
    name = "smash_test",
    srcs = [
        "smash_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":smash",
        "//somnia/test:common",
        "//somnia/test:test_main",
    ],
)

cc_binary(
    name = "smash_benchmark",
    testonly = True,
    srcs = [
        "smash_benchmark.cc",
    ],
    deps = [
        ":smash",
        "@gbenchmark//:benchmark",
    ],
)
