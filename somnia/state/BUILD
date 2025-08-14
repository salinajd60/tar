package(default_visibility = ["//visibility:public"])

cc_library(
    name = "state",
    srcs = [
        "block.cc",
        "execution_state.cc",
        "gas_price_oracle.cc",
        "transaction_batch.cc",
        "transaction_encoding.cc",
    ],
    hdrs = [
        "balance_manager.h",
        "block.h",
        "common_state.h",
        "contract_storage.h",
        "contract_storage.impl.h",
        "execution_chain_state.h",
        "execution_state.h",
        "gas_price_oracle.h",
        "transaction.h",
        "transaction_batch.h",
        "transaction_encoding.h",
        "transaction_merkle_tree.h",
        "//somnia/parameters",
    ],
    deps = [
        ":execution_resource_manager",
        ":execution_state_parameters",
        "//somnia/cabinet",
        "//somnia/contracts",
        "//somnia/crypto",
        "//somnia/data_chains:data_chain_id",
        "//somnia/ice",
        "//somnia/lib",
        "//somnia/parameters",
    ],
)

cc_library(
    name = "execution_state_parameters",
    hdrs = ["execution_state_parameters.h"],
    deps = [
        "//somnia/cabinet:cabinet_parameters",
        "//somnia/ice:ice_parameters",
    ],
)

cc_test(
    name = "contract_storage_test",
    srcs = [
        "contract_storage_test.cc",
    ],
    linkstatic = True,
    deps = [
        "//somnia/contracts",
        "//somnia/execution",
        "//somnia/ice",
        "//somnia/state",
        "//somnia/test:common",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "transaction_merkle_tree_test",
    srcs = [
        "transaction_merkle_tree_test.cc",
    ],
    linkstatic = True,
    deps = [
        "//somnia/state",
        "//somnia/test",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "transaction_encoding_test",
    srcs = [
        "gas_price_oracle_test.cc",
        "transaction_encoding_test.cc",
    ],
    data = [
        "@ethereum_tests//:transaction_tests",
    ],
    linkstatic = True,
    deps = [
        ":state",
        "//somnia/test",
        "//somnia/test:test_main",
        "@com_github_jupp0r_prometheus_cpp//core",
    ],
)

cc_test(
    name = "transaction_batch_test",
    srcs = [
        "transaction_batch_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":state",
        "//somnia/test",
        "//somnia/test:test_main",
    ],
)

cc_library(
    name = "execution_resource_manager",
    hdrs = [
        "execution_resource_manager.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_binary(
    name = "contract_storage_benchmark",
    testonly = True,
    srcs = [
        "contract_storage_benchmark.cc",
    ],
    deps = [
        ":state",
        "//somnia/parameters:parameters_loader",
        "//somnia/test:common",
        "//somnia/test:test_user",
        "@gbenchmark//:benchmark",
    ],
)

filegroup(
    name = "execution_resource_manager_header",
    srcs = glob(["execution_resource_manager.h"]),
)
