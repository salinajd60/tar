package(default_visibility = ["//visibility:public"])

config_setting(
    name = "testing_with_ethereum_gas_model",
    define_values = {
        "testing_with_ethereum_gas_model": "true",
    },
)

cc_library(
    name = "execution_environment",
    srcs = [
        "evm_execution_environment.cc",
        "evm_tracing.cc",
    ],
    hdrs = [
        "ethereum_storage_gas_manager.h",
        "evm_common.h",
        "evm_execution_environment.h",
        "evm_tracing.h",
        "modexp_precompile.h",
    ],
    defines = select({
        ":testing_with_ethereum_gas_model": ["SOMNIA_TESTING_WITH_ETHEREUM_GAS_MODEL=1"],
        "//conditions:default": [],
    }),
    deps = [
        "//somnia/lib",
        "//somnia/parameters",
        "//somnia/state",
    ],
)

cc_library(
    name = "execution",
    srcs = [
        "evm_interpreter.cc",
        "execution_task_queue.cc",
        "transaction_executor.cc",
    ],
    hdrs = [
        "evm_interpreter.h",
        "execution_task_queue.h",
        "local_contract_database.h",
        "precompile_executor.h",
        "transaction_executor.h",
        "transaction_prefetcher.h",
    ],
    deps = [
        ":execution_environment",
        "//somnia/cabinet",
        "//somnia/contracts:enshrined_contracts",
        "//somnia/disruptor",
        "//somnia/lib",
        "//somnia/parameters",
        "//somnia/prism",
        "//somnia/prism:prism_program",
        "//somnia/state",
    ],
)

cc_test(
    name = "execution_test",
    srcs = [
        "evm_interpreter_test.cc",
        "precompile_executor_test.cc",
        "precompile_executor_test.h",
        "transaction_executor_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":execution",
        "//somnia/contracts",
        "//somnia/test:common",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "evm_fuzzer",
    srcs = [
        "evm_fuzzer.cc",
    ],
    linkstatic = True,
    deps = [
        ":execution",
        "//somnia/test:common",
        "//somnia/test:test_main_with_large_stack",
    ],
)

cc_test(
    name = "evm_precompile_test",
    srcs = [
        "evm_precompile_test.cc",
        "precompile_executor_test.h",
    ],
    data = [":evm_test_data_precompiles"],
    linkstatic = True,
    deps = [
        ":execution",
        "//somnia/contracts",
        "//somnia/test:common",
        "//somnia/test:test_main",
    ],
)

cc_binary(
    name = "execution_benchmark",
    testonly = True,
    srcs = [
        "execution_benchmark.cc",
    ],
    deps = [
        ":execution",
        "//somnia/parameters:parameters_loader",
        "//somnia/test",
        "@gbenchmark//:benchmark",
    ],
)

filegroup(
    name = "execution_headers",
    srcs = glob(["*.h"]),
)

filegroup(
    name = "evm_test_data_precompiles",
    srcs = glob(["evm_test_data/precompiles/*.json"]),
)
