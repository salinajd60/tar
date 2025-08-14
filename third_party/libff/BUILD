package(default_visibility = ["//visibility:public"])

cc_library(
    name = "libff",
    srcs = glob(
        [
            "libff/algebra/curves/alt_bn128/**/*.cpp",
            "libff/algebra/curves/*.tcc",
            "libff/algebra/field_utils/**/*.cpp",
            "libff/algebra/field_utils/**/*.tcc",
            "libff/algebra/fields/prime_base/**/*.tcc",
            "libff/algebra/fields/binary/**/*.tcc",
            "libff/algebra/fields/prime_extension/**/*.tcc",
            "libff/common/**/*.cpp",
            "libff/common/**/*.tcc",
        ],
        exclude = [
            "libff/common/tests/**/*",
            "libff/algebra/field_utils/tests/**/*",
        ],
    ),
    hdrs = glob(
        [
            "libff/**/*.hpp",
        ],
    ),
    defines = [
        "BINARY_OUTPUT",
        "CURVE_ALT_BN128",
        "NO_PROCPS",
    ],
    includes = [
        ".",
    ],
    linkopts = [
        "-Wl,--push-state,-Bstatic",
        "-lgmp",
        "-Wl,--pop-state",
    ],
    visibility = [
        "//visibility:public",
    ],
)
