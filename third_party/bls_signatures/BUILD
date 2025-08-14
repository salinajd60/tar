package(default_visibility = ["//visibility:public"])

cc_library(
    name = "bls_signatures",
    srcs = glob(
        ["src/**/*.cpp"],
        exclude = ["src/test*"],
    ),
    hdrs = glob(["src/**/*.hpp"]),
    includes = [
        "src",
    ],
    deps = ["@blst"],
)
