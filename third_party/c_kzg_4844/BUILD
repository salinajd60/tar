load("@//tools/build_rules:embed_binary.bzl", "embed_binary")

package(default_visibility = ["//visibility:public"])

# This embeds the trusted_setup file into the c_kzg_4844 library below.
embed_binary(
    name = "c_kzg_4844_trusted_setup_embedded",
    src = "trusted_setup.txt",
    symbol_name = "c_kzg_4844_trusted_setup_embedded",
)

cc_library(
    name = "c_kzg_4844",
    srcs = glob(
        [
            "**/*.c",
        ],
        exclude = [
            "test/**",
        ],
    ) + [":c_kzg_4844_trusted_setup_embedded"],
    hdrs = glob(
        [
            "**/*.h",
            "**/*.c",
        ],
        exclude = [
            "test/**",
        ],
    ),
    defines = [],
    includes = ["."],
    deps = ["@blst"],
)
