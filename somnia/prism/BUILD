load("//tools/build_rules:embed_binary.bzl", "embed_binary")
load("//tools/build_rules:packaging.bzl", "package_tar")
load(":export_compilation_info.bzl", "export_compilation_info", "transitive_headers")

package(default_visibility = ["//visibility:public"])

# These are the Prism headers required by the generated programs.
cc_library(
    name = "prism_execution_environment",
    hdrs = [
        "operations.h",
        "prism_stack.h",
        "prism_virtual_stack.h",
    ],
    deps = [
        "//somnia/execution:execution_environment",
        "//somnia/lib",
    ],
)

# We use a custom rule to export the header paths and defines needed to compile
# the execution environment, as we use the same paths to compile the Prism generated
# programs.
export_compilation_info(
    name = "execution_compilation_info",
    output_file = "execution_compilation_info.h",
    target = ":prism_execution_environment",
)

# And this is a custom rule which collects all required headers into a filegroup.
transitive_headers(
    name = "execution_transitive_headers",
    target = ":prism_execution_environment",
)

# We create an empty library which requires the transitive headers as runfiles,
# so that we can package them into a tar below.
cc_library(
    name = "execution_transitive_headers_library",
    data = [
        ":execution_transitive_headers",
    ],
)

# This packages up the execution headers into a tar.
package_tar(
    name = "execution_transitive_headers_tar",
    targets = [
        ":execution_transitive_headers_library",
    ],
)

# And this then embeds that tar into the binary.
embed_binary(
    name = "execution_transitive_headers_embedded",
    src = ":execution_transitive_headers_tar",
    symbol_name = "execution_transitive_headers_embedded",
)

cc_library(
    name = "prism_parameters",
    hdrs = [
        "parameters.h",
    ],
)

cc_library(
    name = "prism_program",
    hdrs = [
        "prism_program.h",
        "prism_program_storage.h",
        "program_loader.h",
    ],
    deps = [
        ":prism_execution_environment",
        ":prism_parameters",
        "//somnia/execution:execution_environment",
        "//somnia/lib",
    ],
)

cc_library(
    name = "prism_internal",
    srcs = [
        "clang.cc",
        "prism_assembler_engine.cc",
        ":execution_transitive_headers_embedded",
    ],
    hdrs = [
        "block.h",
        "clang.h",
        "operations.h",
        "prism_assembler.h",
        "prism_assembler_callable_functions.h",
        "prism_assembler_common.h",
        "prism_assembler_engine.h",
        "prism_assembler_register_pool.h",
        "prism_codegen.h",
        "prism_program_storage.h",
        "prism_static_analyzer.h",
        "prism_static_analyzer_types.h",
        "prism_static_op_processor.h",
        ":execution_compilation_info",
    ],
    # We include the headers needed to compile the Prism programs as data, as any test which
    # compiles Prism programs needs them.
    data = [":execution_transitive_headers"],
    deps = [
        ":prism_execution_environment",
        ":prism_program",
        "//somnia/execution:execution_environment",
        "//somnia/lib",
        "@asmjit",
    ],
)

cc_library(
    name = "prism",
    srcs = [
        "prism_compiler.cc",
    ],
    hdrs = [
        "prism_compiler.h",
    ],
    deps = [
        ":prism_execution_environment",
        ":prism_internal",
        ":prism_program",
        "//somnia/execution:execution_environment",
        "//somnia/lib",
        "@asmjit",
    ],
)

cc_test(
    name = "prism_test",
    srcs = [
        "prism_compiler_test.cc",
    ],
    linkstatic = True,
    deps = [
        ":prism",
        ":prism_program",
        "//somnia/contracts",
        "//somnia/execution",
        "//somnia/parameters",
        "//somnia/test:test_main",
    ],
)

cc_test(
    name = "prism_fuzzer",
    srcs = [
        "prism_fuzzer.cc",
    ],
    linkstatic = True,
    # This test currently fails, so only run it on demand.
    tags = ["manual"],
    deps = [
        ":prism",
        ":prism_program",
        "//somnia/contracts",
        "//somnia/execution",
        "//somnia/parameters",
        "//somnia/test:test_main",
    ],
)
