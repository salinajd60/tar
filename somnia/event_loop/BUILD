package(default_visibility = ["//visibility:public"])

cc_library(
    name = "event_loop",
    srcs = [
        "event_loop.cc",
        "throttler.cc",
    ],
    hdrs = [
        "delegate.h",
        "event_loop.h",
        "tcp.h",
        "throttler.h",
        "timer.h",
    ],
    deps = [
        "//somnia/lib",
        "//somnia/smash",
        "@libuv",
        "@tlsuv",
    ],
)

cc_test(
    name = "throttler_test",
    srcs = [
        "throttler_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":event_loop",
        "//somnia/lib",
        "//somnia/smash",
        "//somnia/test:test_main",
        "@spdlog",
    ],
)
