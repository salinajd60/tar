package(default_visibility = ["//visibility:public"])

# From https://github.com/CLIUtils/CLI11/blob/main/BUILD.bazel
cc_library(
    name = "cli11",
    srcs = glob(["src/**/*.cpp"]),
    hdrs = glob(["include/**/*.hpp"]),
    copts = ["-Wno-deprecated-declarations"],
    local_defines = ["CLI11_COMPILE"],
    strip_include_prefix = "/include",
    visibility = ["//visibility:public"],
)
