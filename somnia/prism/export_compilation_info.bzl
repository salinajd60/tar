"""
This is a custom Bazel rule which collects the compilation information such
as include paths that are used to compile a given Bazel target, and exposes
them as a C++ header.

We use this to compile Prism contracts using the same compilation environment
but at runtime.
"""

def _export_compilation_info_impl(ctx):
    # Get the CompilationContext of the C++ target given. This is the type described here:
    # https://bazel.build/rules/lib/builtins/CompilationContext
    compilation_context = ctx.attr.target[CcInfo].compilation_context

    # Load the defines.
    defines = compilation_context.defines.to_list()

    # Load the quoted include paths needed.
    quoted_includes = compilation_context.quote_includes.to_list()

    # And the system include paths needed.
    system_includes = compilation_context.system_includes.to_list()

    # And write this into a dedicated header file.
    header_contents = "#pragma once\n"
    header_contents += "#include <vector>\n"

    # Include the defines.
    header_contents += "inline std::vector<std::string> kCompilationInfoDefines = {"
    for define in defines:
        header_contents += "\"" + define + "\",\n"
    header_contents += "};\n"

    # Then include the quoted includes.
    header_contents += "inline std::vector<std::string> kCompilationInfoQuotedIncludes = {"
    for path in quoted_includes:
        header_contents += "\"" + path + "\",\n"
    header_contents += "};\n"

    # Then include the system includes.
    header_contents += "inline std::vector<std::string> kCompilationInfoSystemIncludes = {"
    for path in system_includes:
        header_contents += "\"" + path + "\",\n"
    header_contents += "};\n"

    # Get the output file.
    header_file = ctx.outputs.output_file

    # Write the header to the output file.
    ctx.actions.write(output = header_file, content = header_contents)

    return [DefaultInfo(files = depset([header_file]))]

# Rule definition
export_compilation_info = rule(
    implementation = _export_compilation_info_impl,
    attrs = {
        # The compilation information of this target will be collected.
        "target": attr.label(providers = [CcInfo]),

        # The compilation information will be placed into a header file with this name.
        "output_file": attr.output(),
    },
)

# This is a rule which adds all transitive headers of a target as a filegroup.
def _transitive_headers_impl(ctx):
    # Get the CompilationContext of the C++ target given. This is the type described here:
    # https://bazel.build/rules/lib/builtins/CompilationContext
    compilation_context = ctx.attr.target[CcInfo].compilation_context

    # Return a rule that includes all transitive headers as a filegroup.
    return [
        DefaultInfo(
            files = depset(compilation_context.headers.to_list()),
        ),
    ]

# Rule definition
transitive_headers = rule(
    implementation = _transitive_headers_impl,
    attrs = {
        # The transitive headers of this target will be collected.
        "target": attr.label(providers = [CcInfo]),
    },
)
