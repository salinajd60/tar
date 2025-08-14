package(default_visibility = ["//visibility:public"])

cc_library(
    name = "resource_system_parameters",
    hdrs = [
        "resource_system_parameters.h",
    ],
    deps = [
        "//somnia/lib",
    ],
)

cc_library(
    name = "protocol",
    srcs = [
        "resource_system.cc",
    ],
    hdrs = [
        "protocol_outgoing_router.h",
        "resource_system.h",
    ],
    deps = [
        ":resource_system_parameters",
        "//somnia/epoch",
        "//somnia/lib",
        "//somnia/transport",
    ],
)
