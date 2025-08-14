package(default_visibility = ["//visibility:public"])

sh_binary(
    name = "test_runner",
    srcs = ["test_runner.sh"],
    data = [
        "@gtest_parallel",
    ],
)

# A cc_test can include this target in it's `data` if it wishes to run the tests using
# https://github.com/google/gtest-parallel
filegroup(
    name = "run_test_in_parallel",
    srcs = ["run_in_parallel_marker.txt"],
)
