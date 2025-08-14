package(default_visibility = ["//visibility:public"])

cc_library(
    name = "debug",
    srcs = [
        "count_total_balance_command.cc",
        "dump_epoch_committee_overrides_command.cc",
        "dump_storage_database_command.cc",
        "get_epoch_committee_command.cc",
        "lookup_storage_key_command.cc",
        "prism_offline_compile_command.cc",
        "replay_chain_command.cc",
    ],
    hdrs = [
        "count_total_balance_command.h",
        "dump_epoch_committee_overrides_command.h",
        "dump_storage_database_command.h",
        "get_epoch_committee_command.h",
        "lookup_storage_key_command.h",
        "prism_offline_compile_command.h",
        "replay_chain_command.h",
    ],
    implementation_deps = [
        "//somnia/api",
        "//somnia/lib",
        "//somnia/node",
        "//somnia/parameters:parameters_loader",
        "//somnia/state",
        "//somnia/test",
    ],
    deps = [
        "//somnia/commands:command_interface",
        "@cli11",
        "@spdlog",
    ],
)
