package(default_visibility = ["//visibility:public"])

cc_library(
    name = "history_parameters",
    hdrs = [
        "history_parameters.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_library(
    name = "history",
    srcs = [
        "bloom_filter.cc",
        "historical_state_executor.cc",
        "history_reader.cc",
        "history_writer.cc",
        "log_bloom_filter.cc",
        "state_subscriber.cc",
    ],
    hdrs = [
        "bloom_filter.h",
        "historical_state_executor.h",
        "history_reader.h",
        "history_writer.h",
        "log_bloom_filter.h",
        "state_subscriber.h",
        "types.h",
    ],
    deps = [
        ":history_parameters",
        "//somnia/state",
        "//somnia/storage",
    ],
)

cc_test(
    name = "history_test",
    srcs = [
        "history_test.cc",
        "log_bloom_filter_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":history",
        "//somnia/test:test_main",
    ],
)
