package(default_visibility = ["//visibility:public"])

cc_library(
    name = "backward_cpp",
    hdrs = ["backward.hpp"],
    defines = ["BACKWARD_HAS_DW"],
    includes = ["."],
    linkopts = [
        "-Wl,--push-state,-Bstatic",
        "-ldw",
        "-lelf",
        "-lz",
        "-llzma",
        "-lbz2",
        "-Wl,--pop-state",
    ],
)
