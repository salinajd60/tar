package(default_visibility = ["//visibility:public"])

cc_library(
    name = "epoch",
    srcs = [
        "certificate.cc",
        "epoch_manager.cc",
    ],
    hdrs = [
        "certificate.h",
        "epoch_manager.h",
    ],
    deps = [
        "//somnia/crypto",
        "//somnia/lib",
        "//somnia/parameters",
    ],
)

cc_library(
    name = "epoch_committee_overrides_parameters",
    srcs = [
        "epoch_committee_override_parameters.cc",
    ],
    hdrs = [
        "epoch_committee_override_parameters.h",
    ],
    deps = [
        "//somnia/crypto",
    ],
)
