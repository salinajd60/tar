import json
import sys
import os
import subprocess

# Get the command line arguments.
bazel_target = sys.argv[1]
bazel_config = sys.argv[2]

# Then run aquery to get the compile commands for the target.
bazel_command = f'bazel aquery --output=jsonproto --config {bazel_config} "mnemonic(\\\"CppCompile\\\", {bazel_target})"'
bazel_json_output = subprocess.check_output(bazel_command, shell=True)
bazel_json = json.loads(bazel_json_output)

# Then get the command line arguments for this target.
command_line_args = bazel_json["actions"][0]["arguments"]

# Merge into a single command.
invocation = " ".join(command_line_args)

# And print the invocation.
print(invocation)
sys.exit(0)
