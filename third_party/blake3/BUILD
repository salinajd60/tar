package(default_visibility = ["//visibility:public"])

cc_library(
    name = "blake3",
    srcs = [
        "c/blake3_avx2_x86-64_unix.S",
        "c/blake3_sse41_x86-64_unix.S",
    ],
    hdrs = glob([
        "c/**/*.h",
    ]) + ["c/blake3.c"],
    includes = ["c"],
    visibility = ["//visibility:public"],
)
