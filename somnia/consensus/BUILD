package(default_visibility = ["//visibility:public"])

cc_library(
    name = "consensus",
    srcs = [
        "consensus_data_chain_manager.cc",
        "consensus_manager.cc",
    ],
    hdrs = [
        "consensus_data_chain_manager.h",
        "consensus_manager.h",
        "consensus_peer_liveness_manager.h",
        "consensus_transaction.h",
    ],
    deps = [
        "//somnia/api",
        "//somnia/contracts:wrappers",
        "//somnia/data_chains",
        "//somnia/lib",
        "//somnia/parameters",
        "//somnia/pbft",
        "//somnia/protocol",
        "//somnia/smash",
        "//somnia/state",
        "//somnia/transport",
    ],
)

cc_test(
    name = "consensus_test",
    srcs = [
        "consensus_data_chain_manager_test.cc",
        "consensus_peer_liveness_manager_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":consensus",
        "//somnia/node",
        "//somnia/test",
        "//somnia/test:test_main",
    ],
)
