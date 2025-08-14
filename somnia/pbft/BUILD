package(default_visibility = ["//visibility:public"])

cc_library(
    name = "pbft_parameters",
    hdrs = [
        "pbft_parameters.h",
    ],
    deps = [
        "//somnia/lib",
        "//somnia/protocol:resource_system_parameters",
    ],
)

cc_library(
    name = "pbft",
    srcs = [
        "pbft_checkpoint_manager.cc",
        "pbft_committed_request_batch_manager.cc",
        "pbft_node.cc",
        "pbft_received_request_manager.cc",
        "pbft_request_sender.cc",
        "pbft_round.cc",
        "pbft_round_manager.cc",
        "pbft_timeout_manager.cc",
        "pbft_view_manager.cc",
    ],
    hdrs = [
        "pbft_checkpoint_manager.h",
        "pbft_committed_request_batch_manager.h",
        "pbft_interface.h",
        "pbft_node.h",
        "pbft_node_context.h",
        "pbft_node_manager_factory.h",
        "pbft_persistent_state.h",
        "pbft_received_request_manager.h",
        "pbft_request_sender.h",
        "pbft_round.h",
        "pbft_round_manager.h",
        "pbft_timeout_manager.h",
        "pbft_types.h",
        "pbft_view_manager.h",
    ],
    deps = [
        ":pbft_parameters",
        "//somnia/epoch",
        "//somnia/lib",
        "//somnia/protocol",
        "//somnia/storage",
    ],
)

cc_test(
    name = "pbft_test",
    srcs = [
        "pbft_test.cc",
    ],
    data = ["//tools/test_runner:run_test_in_parallel"],
    linkstatic = True,
    deps = [
        ":pbft",
        "//somnia/test:common",
        "//somnia/test:test_main",
        "//somnia/test:test_user",
    ],
)

cc_binary(
    name = "pbft_fuzzer",
    srcs = [
        "pbft_fuzzer.cc",
    ],
    linkstatic = True,
    deps = [
        ":pbft",
        "//somnia/node",
        "//somnia/test:common",
        "//somnia/test:test_user",
    ],
)
