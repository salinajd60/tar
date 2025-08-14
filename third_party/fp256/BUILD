package(default_visibility = ["//visibility:public"])

licenses(["permissive"])

cc_library(
    name = "fp256",
    srcs = glob(
        [
            "config.h",
            "src/**/*.c",
            "src/**/*.s",
            "src/**/*.h",
        ],
        exclude = [
            "src/ll/ll_div.c",
        ],
    ),
    hdrs = glob([
        "include/**/*.h",
        "src/ll/ll_div.c",
    ]),
    copts = [
        "-Wno-unused-command-line-argument",
        "-Wno-return-type",
    ],
    includes = [
        "include",
        "src",
    ],
)
