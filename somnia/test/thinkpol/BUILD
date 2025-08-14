package(default_visibility = ["//visibility:public"])

cc_library(
    name = "thinkpol",
    hdrs = [
        "json_test_file.h",
        "thinkpol.h",
        "thinkpol_cuthbert.h",
        "thinkpol_ethereum.h",
        "thinkpol_prism.h",
    ],
    deps = [
        "//somnia/api",
        "//somnia/cuthbert",
        "//somnia/execution",
        "//somnia/lib",
        "//somnia/state",
        "//somnia/test",
    ],
)

cc_binary(
    name = "run_thinkpol_file",
    srcs = [
        "run_thinkpol_file.cc",
    ],
    deps = [
        ":thinkpol",
        "@com_github_gflags_gflags//:gflags",
    ],
)

cc_test(
    name = "run_ethereum_tests_no_trace",
    srcs = [
        "run_ethereum_tests.cc",
    ],
    data = ["@thinkpol_ethereum_tests_no_trace"],
    linkstatic = True,
    local_defines = ["ETHEREUM_TEST_DIRECTORY=\"thinkpol_ethereum_tests_no_trace\""],
    # "manual" is a special Bazel tag which excludes this test target from
    # wildcards, e.g. "bazel test //somnia/...". Remove once the test is stable.
    tags = ["manual"],
    deps = [
        ":thinkpol",
    ],
)

cc_test(
    name = "run_ethereum_tests_with_trace",
    srcs = [
        "run_ethereum_tests.cc",
    ],
    data = ["@thinkpol_ethereum_tests_with_trace"],
    linkstatic = True,
    local_defines = ["ETHEREUM_TEST_DIRECTORY=\"thinkpol_ethereum_tests_with_trace\""],
    # "manual" is a special Bazel tag which excludes this test target from
    # wildcards, e.g. "bazel test //somnia/...". Remove once the test is stable.
    tags = ["manual"],
    deps = [
        ":thinkpol",
    ],
)
