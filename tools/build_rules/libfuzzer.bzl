def libfuzzer_test(name, srcs, **kwargs):
    """
    A test with libFuzzer instrumentation.
    """
    native.cc_test(
        name = name,
        srcs = srcs,
        testonly = True,
        copts = ["-fsanitize=fuzzer-no-link"],
        linkopts = [
            # This is gross, but it's the recommended way to link libFuzzer as a library. See:
            # https://llvm.org/docs/LibFuzzer.html#using-libfuzzer-as-a-library
            "/usr/lib/llvm-19/lib/clang/19/lib/linux/libclang_rt.fuzzer_no_main-x86_64.a",
        ],
        linkstatic = True,
        **kwargs
    )

def libfuzzer_endless_test(name, srcs, **kwargs):
    """
    A test with libFuzzer instrumentation, which runs endlessly.
    """
    libfuzzer_test(
        name = name,
        srcs = srcs,
        timeout = "eternal",
        # "manual" is a special Bazel tag which excludes this test target from
        # wildcards, e.g. "bazel test //somnia/...".
        tags = ["manual"],
        **kwargs
    )
