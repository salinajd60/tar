package(default_visibility = ["//visibility:public"])

cc_binary(
    name = "somnia",
    srcs = [
        "main.cc",
    ],
    linkopts = [
        # We compress the debug info for a smaller binary.
        "-gz",
    ],
    deps = [
        "//somnia/commands",
        "//somnia/commands/debug",
        "//somnia/commands/test",
    ],
)
