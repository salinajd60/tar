# Extracts a tarball into a repo in "external/".

def _unpack_local_archive_impl(ctx):
    ctx.extract(ctx.attr.src)

    ctx.file("BUILD", 'filegroup(name = "' + ctx.name + '", srcs = glob(["**/*"]), visibility = ["//visibility:public"])\n')

unpack_local_archive = repository_rule(
    attrs = {
        "src": attr.label(mandatory = True, allow_single_file = True),
    },
    implementation = _unpack_local_archive_impl,
    local = True,
)
