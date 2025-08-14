package(default_visibility = ["//visibility:public"])

cc_library(
    name = "disruptor",
    srcs = [
        "disruptor_ring_buffer.cc",
    ],
    hdrs = [
        "consumer.h",
        "disruptor_ring_buffer.h",
        "dynamic_disruptor.h",
        "producer.h",
        "sequence.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_test(
    name = "disruptor_test",
    srcs = [
        "disruptor_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":disruptor",
        "//somnia/test:test_main",
    ],
)

cc_binary(
    name = "disruptor_benchmark",
    testonly = True,
    srcs = [
        "disruptor_benchmark.cc",
    ],
    deps = [
        ":disruptor",
        "@gbenchmark//:benchmark",
    ],
)
