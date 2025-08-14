package(default_visibility = ["//visibility:public"])

cc_library(
    name = "data_chain_id",
    hdrs = [
        "data_chain_id.h",
    ],
    deps = [
        "//somnia/lib",
        "//somnia/smash",
    ],
)

cc_library(
    name = "data_chains",
    srcs = [
        "data_chain.cc",
        "data_chain_compressor.cc",
        "data_chain_store.cc",
    ],
    hdrs = [
        "data_chain.h",
        "data_chain_compressor.h",
        "data_chain_store.h",
    ],
    deps = [
        ":data_chain_id",
        "//somnia/disruptor",
        "//somnia/lib",
        "//somnia/mempool",
        "//somnia/parameters",
        "//somnia/protocol",
        "//somnia/smash",
        "//somnia/state",
    ],
)

cc_library(
    name = "data_chain_proposer",
    srcs = [
        "data_chain_proposer.cc",
    ],
    hdrs = [
        "data_chain_proposer.h",
    ],
    deps = [
        "//somnia/consensus",
        "//somnia/lib",
        "//somnia/protocol",
        "//somnia/state",
    ],
)

cc_test(
    name = "data_chain_test",
    srcs = [
        "data_chain_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":data_chains",
        "//somnia/node",
        "//somnia/test",
        "//somnia/test:test_main",
    ],
)
