package(default_visibility = ["//visibility:public"])

cc_library(
    name = "cuthbert",
    srcs = [
        "cuthbert.cc",
        "cuthbert_database.h",
        "cuthbert_executor.h",
    ],
    hdrs = [
        "cuthbert.h",
    ],
    implementation_deps = [
        "@evmone",
    ],
    deps = [
        "//somnia/api",
        "//somnia/history",
        "//somnia/lib",
    ],
)

cc_test(
    name = "cuthbert_test",
    srcs = [
        "cuthbert_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":cuthbert",
        "//somnia/test",
        "@com_google_googletest//:gtest_main",
    ],
)

cc_test(
    name = "cuthbert_fuzzer",
    srcs = [
        "cuthbert_fuzzer.cc",
    ],
    linkstatic = True,
    deps = [
        ":cuthbert",
        "//somnia/test:common",
        "//somnia/test:test_main_with_large_stack",
    ],
)
