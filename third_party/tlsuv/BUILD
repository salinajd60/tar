licenses(["notice"])

cc_library(
    name = "tlsuv",
    srcs = [
        "src/alloc.c",
        "src/base64.c",
        "src/connector.c",
        "src/keychain.c",
        "src/openssl/engine.c",
        "src/openssl/keys.c",
        "src/p11.c",
        "src/p11.h",
        "src/socket.c",
        "src/tls_engine.c",
        "src/tlsuv.c",
        "src/um_debug.c",
        "src/um_debug.h",
        "src/util.h",
    ],
    hdrs = glob([
        "include/**/*.h",
        "src/**/*.h",
    ]),
    copts = [
        "-DTLSUV_HTTP=OFF",
        "-DUSE_OPENSSL",
        "-Wno-bitwise-op-parentheses",
        "-Wno-unused-variable",
        "-Wno-unused-function",
    ],
    defines = [
        "TLSUV_HTTP=OFF",
        "USE_OPENSSL",
    ],
    includes = [
        "include",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "@libuv",
    ],
)
