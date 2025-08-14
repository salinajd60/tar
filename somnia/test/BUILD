package(default_visibility = ["//visibility:public"])

cc_library(
    name = "common",
    hdrs = [
        "common.h",
        "verify_metrics.h",
    ],
    deps = [
        "//somnia/contracts",
        "//somnia/lib",
        "@com_google_fuzztest//fuzztest",
        "@com_google_googletest//:gtest",
    ],
)

cc_library(
    name = "test_main",
    srcs = [
        "test_main.cc",
    ],
    deps = [
        ":common",
        "//somnia/lib",
        "@com_google_absl//absl/strings",
        "@com_google_fuzztest//fuzztest:init_fuzztest",
    ],
)

cc_library(
    name = "test_main_with_large_stack",
    srcs = [
        "test_main.cc",
    ],
    copts = ["-DSOMNIA_TEST_MAIN_RUN_WITH_LARGE_STACK=1"],
    deps = [
        ":common",
        "//somnia/lib",
        "@com_google_absl//absl/strings",
        "@com_google_fuzztest//fuzztest:init_fuzztest",
    ],
)

cc_library(
    name = "test_user",
    srcs = ["test_user.cc"],
    hdrs = [
        "test_user.h",
    ],
    deps = [
        "//somnia/crypto",
        "//somnia/epoch",
        "//somnia/lib",
    ],
)

cc_library(
    name = "test",
    hdrs = [
        "transaction_generator.h",
        "transaction_generators/erc20_token.h",
        "transaction_generators/erc721_mint.h",
        "transaction_generators/native_token.h",
        "transaction_generators/uniswap.h",
        "transaction_log_storage.h",
    ],
    deps = [
        ":common",
        ":test_main",
        ":test_user",
        "//somnia/contracts",
        "//somnia/contracts:wrappers",
        "//somnia/data_chains",
        "//somnia/execution",
        "//somnia/genesis",
        "//somnia/state",
    ],
)

cc_library(
    name = "in_process_deployment",
    hdrs = [
        "in_process_deployment.h",
    ],
    deps = [
        ":test",
        "//somnia/load_tester",
        "//somnia/node",
        "//somnia/parameters:parameters_loader",
    ],
)

cc_binary(
    name = "in_process_deployment_main",
    srcs = [
        "in_process_deployment_main.cc",
    ],
    deps = [
        ":in_process_deployment",
        "//somnia/node",
        "@cli11",
    ],
)
