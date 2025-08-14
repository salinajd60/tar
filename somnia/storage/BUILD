package(default_visibility = ["//visibility:public"])

cc_library(
    name = "storage_parameters",
    hdrs = [
        "storage_parameters.h",
    ],
    deps = [
        "//somnia/lib",
        "//somnia/protocol:resource_system_parameters",
    ],
)

cc_library(
    name = "storage",
    srcs = [
        "snapshottable_file.cc",
        "storage_archive_manager.cc",
        "storage_archive_source.cc",
        "storage_database.cc",
        "storage_database_protocol_sharing.cc",
    ],
    hdrs = [
        "snapshottable_file.h",
        "storage_archive_manager.h",
        "storage_archive_source.h",
        "storage_database.h",
        "storage_database_protocol_sharing.h",
        "storage_key.h",
    ],
    implementation_deps = [
        "@rocksdb",
    ],
    deps = [
        ":storage_parameters",
        "//somnia/lib",
        "//somnia/protocol",
        "//somnia/transport",
    ],
)

cc_test(
    name = "storage_test",
    srcs = [
        "snapshottable_file_test.cc",
        "storage_database_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":storage",
        "//somnia/test:common",
        "//somnia/test:test_main",
    ],
)
