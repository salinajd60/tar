package(default_visibility = ["//visibility:public"])

cc_library(
    name = "blst",
    srcs = glob([
        "src/server.c",
        "build/assembly.S",
    ]),
    hdrs = glob(
        [
            "src/**/*.h",
            "src/**/*.c",
            "src/**/*.hpp",
            "bindings/*.h",
            "bindings/*.hpp",
            "build/**/*.s",
            "build/**/*.S",
        ],
    ),
    defines = ["__ADX__"],
    includes = [
        "bindings",
        "build",
        "src",
    ],
)
