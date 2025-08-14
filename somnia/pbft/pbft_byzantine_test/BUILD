package(default_visibility = ["//visibility:public"])

cc_test(
    name = "pbft_byzantine_test",
    srcs = [
        "pbft_byzantine_test.cc",
    ],
    data = ["//tools/test_runner:run_test_in_parallel"],
    linkstatic = True,
    deps = [
        ":pbft_byzantine_test_headers",
        "//somnia/node",
        "//somnia/pbft",
        "//somnia/test:common",
        "//somnia/test:test_main",
        "//somnia/test:test_user",
    ],
)

cc_library(
    name = "pbft_byzantine_test_headers",
    hdrs = [
        "pbft_byzantine_configurations.h",
        "pbft_checkpoint_byzantine.h",
        "pbft_request_sender_byzantine.h",
        "pbft_round_byzantine.h",
        "pbft_view_byzantine.h",
    ],
    deps = [
        "//somnia/node",
        "//somnia/pbft",
        "//somnia/test:common",
    ],
)
