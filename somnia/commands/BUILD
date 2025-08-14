package(default_visibility = ["//visibility:public"])

cc_library(
    name = "commands",
    srcs = [
        "archive_gcp_command.cc",
        "archive_tar_command.cc",
        "create_epoch_archive_command.cc",
        "create_genesis_block_command.cc",
        "generate_private_keys_command.cc",
        "get_validator_info_command.cc",
        "join_validator_set_command.cc",
        "leave_validator_set_command.cc",
        "node_command.cc",
        "reset_starting_block_command.cc",
        "restore_storage_database_backup_command.cc",
    ],
    hdrs = [
        "archive_gcp_command.h",
        "archive_tar_command.h",
        "create_epoch_archive_command.h",
        "create_genesis_block_command.h",
        "generate_private_keys_command.h",
        "get_validator_info_command.h",
        "join_validator_set_command.h",
        "leave_validator_set_command.h",
        "node_command.h",
        "reset_starting_block_command.h",
        "restore_storage_database_backup_command.h",
    ],
    deps = [
        ":command_interface",
        "//somnia/api",
        "//somnia/genesis",
        "//somnia/load_tester",
        "//somnia/node",
        "//somnia/parameters:parameters_loader",
        "//somnia/test:test_user",
        "//somnia/test/gremlin",
        "//somnia/transport",
        "@cli11",
        "@spdlog",
    ],
)

cc_library(
    name = "command_interface",
    hdrs = ["command.h"],
)
