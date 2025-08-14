package(default_visibility = ["//visibility:public"])

cc_library(
    name = "test",
    srcs = [
        "add_test_validator_command.cc",
        "create_test_user_set_command.cc",
        "execution_benchmark_command.cc",
        "fund_test_user_set_command.cc",
        "get_test_user_keys_command.cc",
        "gremlin_command.cc",
        "load_tester_command.cc",
        "remove_test_validator_command.cc",
        "single_sender_load_test_command.cc",
    ],
    hdrs = [
        "add_test_validator_command.h",
        "create_test_user_set_command.h",
        "execution_benchmark_command.h",
        "fund_test_user_set_command.h",
        "get_test_user_keys_command.h",
        "gremlin_command.h",
        "load_tester_command.h",
        "remove_test_validator_command.h",
        "single_sender_load_test_command.h",
    ],
    deps = [
        "//somnia/commands:command_interface",
        "//somnia/genesis",
        "//somnia/load_tester",
        "//somnia/parameters:parameters_loader",
        "//somnia/test:test_user",
        "//somnia/test/gremlin",
        "//somnia/transport",
        "@cli11",
        "@spdlog",
    ],
)
