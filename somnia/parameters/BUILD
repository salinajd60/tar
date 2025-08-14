package(default_visibility = ["//visibility:public"])

cc_library(
    name = "parameters",
    hdrs = [
        "local_parameters.h",
        "parameters.h",
        "protocol_parameters.h",
    ],
    deps = [
        "//somnia/api:api_parameters",
        "//somnia/epoch:epoch_committee_overrides_parameters",
        "//somnia/history:history_parameters",
        "//somnia/ice:ice_parameters",
        "//somnia/lib",
        "//somnia/mempool:mempool_parameters",
        "//somnia/parameters/transaction_injection",
        "//somnia/pbft:pbft_parameters",
        "//somnia/prism:prism_parameters",
        "//somnia/state:execution_state_parameters",
        "//somnia/storage:storage_parameters",
        "//somnia/transport",
    ],
)

cc_library(
    name = "parameters_loader",
    srcs = ["parameters_loader.cc"],
    hdrs = [
        "parameters_loader.h",
    ],
    implementation_deps = [
        "@cli11",
        "@com_github_gflags_gflags//:gflags",
        "@glaze",
    ],
    deps = [
        ":parameters",
        "//somnia/state:execution_state_parameters",
    ],
)
