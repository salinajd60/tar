package(default_visibility = ["//visibility:public"])

cc_library(
    name = "evmone",
    srcs = glob([
        "lib/**/*.cpp",
        "test/state/precompiles.cpp",
        "test/state/precompiles_gmp.cpp",
    ]),
    hdrs = glob([
        "include/**/*.hpp",
        "lib/**/*.hpp",
        "include/**/*.h",
        "lib/**/*.h",
        "test/state/precompiles*.hpp",
        "test/utils/**/*.hpp",
    ]),
    copts = [
        # evmone does not support C++23 yet.
        "-std=c++20",
        "-Wno-unknown-attributes",
    ],
    defines = [
        "EVMONE_X86_64_ARCH_LEVEL=2",
        "PROJECT_VERSION=\\\"0.15.0\\\"",
        "EVMONE_PRECOMPILES_GMP=1",
    ],
    includes = [
        "include",
        "lib",
        "test/state",
    ],
    deps = [
        "@blst",
        "@ethash",
        "@evmc",
        "@intx",
    ],
)
