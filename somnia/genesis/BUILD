package(default_visibility = ["//visibility:public"])

cc_library(
    name = "genesis",
    srcs = [
        "eth_genesis_state.cc",
        "genesis_block_generator.cc",
        "genesis_state.cc",
    ],
    hdrs = [
        "eth_genesis_state.h",
        "genesis_block_generator.h",
        "genesis_state.h",
    ],
    deps = [
        "//somnia/contracts",
        "//somnia/contracts:wrappers",
        "//somnia/data_chains",
        "//somnia/execution",
        "//somnia/history",
        "//somnia/state",
    ],
)
