licenses(["notice"])

genrule(
    name = "build_version",
    srcs = glob([".git/**/*"]) + [
        "util/build_version.cc.in",
    ],
    outs = [
        "util/build_version.cc",
    ],
    # `git rev-parse HEAD` returns the SHA, but it does not work in all the environments
    # when combined with bazel sandboxing
    cmd = "sed -e s/@@GIT_SHA@@/NO_TAG/ -e s/@@GIT_DATE_TIME@@/$$(date +%F)/ -e s/@GIT_MOD@/0/ " +
          " -e s/@ROCKSDB_PLUGIN_BUILTINS@// -e s/@ROCKSDB_PLUGIN_EXTERNS@// " +
          "external/_main~_repo_rules~rocksdb/util/build_version.cc.in >> $(@)",
)

cc_library(
    name = "rocksdb",
    srcs = glob(
        [
            "**/*.h",
            "**/*.cc",
        ],
        exclude = [
            "java/**",
            "**/*bench.cc",
            "**/*fuzzer.cc",
            "**/*test.cc",
            "**/*test_util.cc",
            "**/*test2.cc",
            "**/testharness.cc",
            "**/mock_table.cc",
            "**/test*.cc",
            "examples/**",
            "third-party/**",
            "tools/**",
            "db_stress_tool/**",
        ],
    ) + [":build_version"],
    hdrs = glob([
        "include/rocksdb/**/*.h",
    ]),
    copts = [
        "-DGFLAGS=gflags",
        "-Wno-invalid-offsetof",
        "-Wno-unused-const-variable",
        # RocksDB does not currently compile with C++23 and libc++, due to this problem:
        # https://stackoverflow.com/questions/78040562/did-the-rules-for-nullptr-init-of-unique-ptr-change-in-c23
        #
        # For now we compile RocksDB using the C++20 standard.
        "-std=c++20",
    ],
    defines = [
        "ROCKSDB_FALLOCATE_PRESENT",
        "ROCKSDB_LIB_IO_POSIX",
        "ROCKSDB_MALLOC_USABLE_SIZE",
        "ROCKSDB_PLATFORM_POSIX",
        "ROCKSDB_SCHED_GETCPU_PRESENT",
        "ROCKSDB_AUXV_GETAUXVAL_PRESENT",
        "ROCKSDB_NO_DYNAMIC_EXTENSION",
        "ROCKSDB_PTHREAD_ADAPTIVE_MUTEX",
        "ROCKSDB_RANGESYNC_PRESENT",
        "ROCKSDB_USE_RTTI",
        "ROCKSDB_SUPPORT_THREAD_LOCAL",
        "HAVE_SSE42",
        "ZSTD",
        "ZSTD_STATIC_LINKING_ONLY",
        "OS_LINUX",
        # This is a patch we have made to RocksDB to control its behaviour for our use case.
        # These are documented in the modifications, which can be seen by applying the patches in
        # `./patches` to the included RocksDB commit.
        "SOMNIA_RUN_BLOB_GC_DURING_NORMAL_COMPACTION=false",
    ],
    includes = [
        "include",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "@com_github_gflags_gflags//:gflags",
        "@zstd",
    ],
)
