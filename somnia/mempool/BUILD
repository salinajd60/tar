package(default_visibility = ["//visibility:public"])

cc_library(
    name = "mempool_parameters",
    hdrs = [
        "mempool_parameters.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_library(
    name = "mempool",
    srcs = [
        "in_flight_transaction_tracker.h",
        "mempool.cc",
        "mempool.h",
        "mempool_block_creator.h",
        "mempool_callback_processor.h",
        "mempool_transaction_batch_builder.h",
        "mempool_transaction_queue.h",
        "mempool_transaction_validator.h",
        "non_validator_mempool.h",
        "validator_mempool.h",
    ],
    hdrs = [
        "mempool.h",
        "mempool_common.h",
    ],
    deps = [
        ":mempool_parameters",
        "//somnia/state",
    ],
)

cc_test(
    name = "mempool_test",
    srcs = [
        "non_validator_mempool_test.cc",
        "validator_mempool_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":mempool",
        "//somnia/test:common",
        "//somnia/test:test_main",
        "//somnia/test:test_user",
    ],
)
