import json
import sys
import os
import subprocess

# The arguments are what is given to us by godbolt.
godbolt_arguments = sys.argv[1:]

# Parse out the special bazel flags.
bazel_target = "//somnia"
bazel_config = "release"
i = 0
while i < len(godbolt_arguments):
    if godbolt_arguments[i].startswith("-bazel_target="):
        # This is the bazel target argument. Extract the cc file.
        bazel_target = godbolt_arguments[i].replace("-bazel_target=", "")

        # And then remove it.
        del godbolt_arguments[i]

    elif godbolt_arguments[i].startswith("-bazel_config="):
        # This is the bazel config. Extract and replace it.
        bazel_config = godbolt_arguments[i].replace("-bazel_config=", "")

        # And then remove it.
        del godbolt_arguments[i]

    else:
        # Keep this argument.
        i = i + 1

if bazel_target is None:
    print(f'Failed to find -bazel_target=<source> command line argument.')
    sys.exit(1)

# Then run aquery to get the compile commands for the target.
bazel_command = f'bazel aquery --output=jsonproto --config {bazel_config} "mnemonic(\\\"CppCompile\\\", {bazel_target})"'
bazel_json_output = subprocess.check_output(bazel_command, shell=True)
bazel_json = json.loads(bazel_json_output)

# Then get the command line arguments for this target.
command_line_args = bazel_json["actions"][0]["arguments"]

# Then strip the actual source file flag, and the output file flag.
i = 0
while i + 1 < len(command_line_args):
    if command_line_args[i] == "-c":
        # This is the source file.
        del command_line_args[i]
        del command_line_args[i]
    elif command_line_args[i] == "-o":
        # This is the output file.
        del command_line_args[i]
        del command_line_args[i]
    else:
        # This is neither. Move on.
        i = i + 1

# Then append the godbolt arguments onto the invocation.
invocation = command_line_args + godbolt_arguments

# Merge into a single command.
invocation = " ".join(invocation)

# And print the invocation.
print(invocation)
sys.exit(0)
