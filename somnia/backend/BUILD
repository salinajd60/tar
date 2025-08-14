package(default_visibility = ["//visibility:public"])

cc_library(
    name = "backend",
    srcs = ["backend_pipeline.cc"],
    hdrs = [
        "backend_pipeline.h",
        "common.h",
        "decode_stage.h",
        "execute_stage.h",
        "history_stage.h",
        "validate_stage.h",
    ],
    deps = [
        "//somnia/contracts:wrappers",
        "//somnia/data_chains",
        "//somnia/disruptor",
        "//somnia/history",
        "//somnia/lib",
        "//somnia/mempool",
        "//somnia/state",
    ],
)
