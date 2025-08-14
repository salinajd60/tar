#!/bin/bash

set -e -x

# Add the runner user.
useradd -ms /bin/bash -u $USER_ID runner

# Add the runner user to the docker group.
usermod -a -G docker runner

# And then symlink the mounted host files into the home folder.
ln -s /host_cache /home/runner/.cache
ln -s /host_docker /home/runner/.docker

# Combine all arguments into a single command string
command_to_run="$*"

# And run the command as this user.
su runner -c "$command_to_run"