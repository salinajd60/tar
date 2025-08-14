package(default_visibility = ["//visibility:public"])

cc_library(
    name = "api_parameters",
    hdrs = [
        "api_client_parameters.h",
        "api_parameters.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_library(
    name = "api_common",
    srcs = ["api_common.cc"],
    hdrs = ["api_common.h"],
    deps = [
        "//somnia/lib",
        "//somnia/parameters",
        "//somnia/state",
        "//somnia/transport",
    ],
)

cc_library(
    name = "api_headers",
    hdrs = [
        "api_client.h",
        "api_client.impl.h",
        "api_dispatcher.h",
        "api_encoding.h",
        "api_encoding_impl.h",
        "api_filter.h",
        "api_host_interface.h",
        "api_http_server.h",
        "api_proxy.h",
        "api_rpc_recorder.h",
        "api_server.h",
        "api_sharded_dispatcher.h",
        "api_shared_resources.h",
        "api_subscriber.h",
        "api_websocket_server.h",
        "handlers/api_subscriptions.h",
        "handlers/debug_api_handlers.h",
        "handlers/eth_api_handlers.h",
        "handlers/eth_api_types.h",
        "handlers/somnia_api_handlers.h",
        "handlers/somnia_api_types.h",
        "tracing/api_call_tracer.h",
        "tracing/api_gas_correction_tracer.h",
        "tracing/api_op_tracer.h",
        "tracing/api_prestate_tracer.h",
        "transaction_batcher_client.h",
    ],
    deps = [
        ":api_common",
        "//somnia/data_chains",
        "//somnia/execution",
        "//somnia/history",
        "//somnia/lib",
        "//somnia/parameters",
        "//somnia/state",
    ],
)

# See explanation in api_dispatcher_handler_registry.cc
cc_library(
    name = "api_handler_registry_0",
    srcs = [
        "api_dispatcher_handler_registry.cc",
    ],
    local_defines = ["API_DISPATCHER_HANDLER_REGISTRY_INDEX=0"],
    deps = [
        ":api_headers",
    ],
)

cc_library(
    name = "api_handler_registry_1",
    srcs = [
        "api_dispatcher_handler_registry.cc",
    ],
    local_defines = ["API_DISPATCHER_HANDLER_REGISTRY_INDEX=1"],
    deps = [
        ":api_headers",
    ],
)

cc_library(
    name = "api_handler_registry_2",
    srcs = [
        "api_dispatcher_handler_registry.cc",
    ],
    local_defines = ["API_DISPATCHER_HANDLER_REGISTRY_INDEX=2"],
    deps = [
        ":api_headers",
    ],
)

cc_library(
    name = "api_handler_registry_3",
    srcs = [
        "api_dispatcher_handler_registry.cc",
    ],
    local_defines = ["API_DISPATCHER_HANDLER_REGISTRY_INDEX=3"],
    deps = [
        ":api_headers",
    ],
)

cc_library(
    name = "api",
    srcs = [
        "api_client.cc",
        "api_dispatcher.cc",
        "api_filter.cc",
        "api_server.cc",
        "handlers/api_subscriptions.cc",
        "handlers/debug_api_handlers.cc",
        "handlers/eth_api_handlers.cc",
        "handlers/eth_api_types.cc",
        "handlers/somnia_api_handlers.cc",
        "handlers/somnia_api_types.cc",
        "transaction_batcher_client.cc",
    ],
    deps = [
        ":api_handler_registry_0",
        ":api_handler_registry_1",
        ":api_handler_registry_2",
        ":api_handler_registry_3",
        ":api_headers",
    ],
)

cc_test(
    name = "api_test",
    srcs = [
        "api_dispatcher_test.cc",
        "api_integration_test.cc",
        "handlers/api_handler_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":api",
        "//somnia/test",
        "//somnia/test:in_process_deployment",
        "//somnia/test:test_main",
        "@com_github_jupp0r_prometheus_cpp//core",
    ],
)
