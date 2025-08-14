# This will package all files and dependent runfiles from a list of targets into a tar.
def _package_tar_impl(ctx):
    # Collect and merge all runfiles from the targets.
    all_runfiles_list = []
    for target in ctx.attr.targets:
        all_runfiles_list.append(target.default_runfiles)
    all_runfiles = ctx.runfiles(files = [])
    all_runfiles = all_runfiles.merge_all(all_runfiles_list)

    # Then collect the absolute file paths for the files, as well as the path that
    # should be in the tar.
    absolute_paths = []
    paths_in_tar = []
    for file in all_runfiles.files.to_list():
        absolute_paths.append(file.path)

        # The path in the tar should be the `short_path`, but any path starting with `..` needs to be replaced with `external`.
        path_in_tar = file.short_path
        if path_in_tar.startswith("../"):
            path_in_tar = path_in_tar.replace("../", "external/")
        paths_in_tar.append(path_in_tar)

    # Write a script which creates a staging directory and copies all files into the staging
    # directory at the correct path for the tar.
    script_commands = ["mkdir -p staging"]
    for absolute_path, tar_path in zip(absolute_paths, paths_in_tar):
        script_commands.append("mkdir -p staging/$(dirname '{0}')".format(tar_path))
        script_commands.append("cp '{0}' 'staging/{1}'".format(absolute_path, tar_path))

    # Declare the output .tar file.
    output_tar = ctx.actions.declare_file(ctx.label.name + ".tar")

    # Then add the command to tar staging.
    script_commands.append("tar --dereference -cf {0} -C staging .".format(output_tar.path))

    # Add an action to run this script.
    ctx.actions.run_shell(
        outputs = [output_tar],
        inputs = all_runfiles.files,
        command = "\n".join(script_commands),
    )

    # Return the DefaultInfo so other rules can depend on the generated tar file
    return [
        DefaultInfo(
            files = depset([output_tar]),
        ),
    ]

package_tar = rule(
    implementation = _package_tar_impl,
    attrs = {
        "targets": attr.label_list(allow_files = True),
    },
)
