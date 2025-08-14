package(default_visibility = ["//visibility:public"])

cc_library(
    name = "node",
    srcs = [
        "api_server_actor.cc",
        "backend_actor.cc",
        "bootstrap_actor.cc",
        "consensus_actor.cc",
        "cuthbert_actor.cc",
        "data_chain_proposer_actor.cc",
        "data_network.cc",
        "node.cc",
        "node_actor_manager.cc",
        "peer_data_chain_actor.cc",
        "peer_network_actor.cc",
        "protocol_network.cc",
        "storage_database_actor.cc",
        "transaction_sender_actor.cc",
    ],
    hdrs = [
        "api_server_actor.h",
        "backend_actor.h",
        "bootstrap_actor.h",
        "consensus_actor.h",
        "cuthbert_actor.h",
        "data_chain_proposer_actor.h",
        "data_network.h",
        "node.h",
        "node_actor_manager.h",
        "peer_data_chain_actor.h",
        "peer_network_actor.h",
        "protocol_network.h",
        "storage_database_actor.h",
        "transaction_sender_actor.h",
    ],
    deps = [
        "//somnia/api",
        "//somnia/backend",
        "//somnia/consensus",
        "//somnia/contracts:wrappers",
        "//somnia/cuthbert",
        "//somnia/data_chains",
        "//somnia/data_chains:data_chain_proposer",
        "//somnia/execution",
        "//somnia/lib",
        "//somnia/pbft",
        "//somnia/protocol",
        "//somnia/transport",
    ],
)

cc_test(
    name = "node_test",
    srcs = [
        "node_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":node",
        "//somnia/test:in_process_deployment",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "protocol_network_test",
    srcs = [
        "protocol_network_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":node",
        "//somnia/parameters",
        "//somnia/parameters:parameters_loader",
        "//somnia/test:common",
        "//somnia/test:test_main",
        "@com_github_jupp0r_prometheus_cpp//core",
    ],
)

cc_binary(
    name = "node_test_limited",
    srcs = [
        "node_test.cc",
    ],
    copts = ["-DONLY_SINGLE_NODE_TEST"],
    linkstatic = True,
    deps = [
        ":node",
        "//somnia/test:in_process_deployment",
        "//somnia/test:test_main",
    ],
)
