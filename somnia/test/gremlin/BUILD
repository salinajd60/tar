package(default_visibility = ["//visibility:public"])

cc_library(
    name = "gremlin",
    srcs = [
        "gremlin.cc",
        "gremlin_strategies.cc",
        "transaction_generator.cc",
        "transaction_log_reader.cc",
        "user_manager.cc",
    ],
    hdrs = [
        "gremlin.h",
        "gremlin_strategies.h",
        "rpc_replayer.h",
        "transaction_generator.h",
        "transaction_log_reader.h",
        "user_manager.h",
    ],
    deps = [
        "//somnia/api",
        "//somnia/lib",
        "//somnia/test:test_user",
        "@spdlog",
    ],
)
