package(default_visibility = ["//visibility:public"])

config_setting(
    name = "somnia_antithesis",
    define_values = {
        "somnia_antithesis": "true",
    },
)

cc_library(
    name = "antithesis",
    hdrs = ["antithesis.h"],
    defines = select({
        "//somnia/lib/antithesis:somnia_antithesis": ["SOMNIA_ANTITHESIS"],
        "//conditions:default": [],
    }),
    deps = [
        "@antithesis_sdk",
    ],
)
