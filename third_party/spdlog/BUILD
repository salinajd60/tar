licenses(["notice"])

cc_library(
    name = "spdlog",
    srcs = glob([
        "src/**/*.cpp",
    ]),
    hdrs = glob([
        "include/**/*.h",
    ]),
    copts = ["-w"],
    defines = [
        "SPDLOG_FMT_EXTERNAL",
        "SPDLOG_COMPILED_LIB",
    ],
    includes = ["include"],
    visibility = ["//visibility:public"],
    deps = ["@fmt"],
)

filegroup(
    name = "spdlog_headers",
    srcs = glob(["include/**/*.h"]),
    visibility = ["//visibility:public"],
)
