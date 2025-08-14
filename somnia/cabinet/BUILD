package(default_visibility = ["//visibility:public"])

cc_library(
    name = "cabinet_parameters",
    hdrs = [
        "parameters.h",
    ],
)

cc_library(
    name = "cabinet",
    srcs = [
        "cabinet.cc",
        "cabinet_thread_safe_reader.cc",
        "contract_stager.cc",
    ],
    hdrs = [
        "cabinet.h",
        "cabinet_thread_safe_reader.h",
        "contract_stager.h",
    ],
    deps = [
        ":cabinet_parameters",
        "//somnia/lib",
        "//somnia/smash",
        "//somnia/storage",
    ],
)

cc_test(
    name = "cabinet_test",
    srcs = [
        "cabinet_test.cc",
        "contract_stager_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":cabinet",
        "//somnia/test:common",
        "//somnia/test:test_main",
    ],
)
