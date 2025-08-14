package(default_visibility = ["//visibility:public"])

cc_library(
    name = "secp256k1",
    srcs = glob(
        [
            "src/**/*.c",
            "src/**/*.h",
        ],
        exclude = [
            "src/**/*_tests.c",
            "src/**/tests*.c",
            "src/**/bench*.c",
            "src/**/gen_context.c",
            "src/**/precompute_ecmult.c",
            "src/**/precompute_ecmult_gen.c",
        ],
    ),
    hdrs = glob([
        "include/**/*.h",
    ]),
    copts = ["-Wno-unused-function"],
    defines = ["ENABLE_MODULE_RECOVERY"],
    includes = ["include"],
    deps = [],
)
