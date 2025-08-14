#!/usr/bin/env bash

set -e -u -x -o pipefail

cd "$(dirname "$0")/../"

BAZEL_BUILDTOOLS_VERSION=v7.1.1
BUILDTOOLS_INSTALL_DIR="$HOME/.local/bin"

# Buildifier and others are requires to run our linter.
wget https://github.com/bazelbuild/buildtools/releases/download/${BAZEL_BUILDTOOLS_VERSION}/buildifier-linux-amd64 \
 -O ${BUILDTOOLS_INSTALL_DIR}/buildifier
wget https://github.com/bazelbuild/buildtools/releases/download/${BAZEL_BUILDTOOLS_VERSION}/buildozer-linux-amd64 \
 -O ${BUILDTOOLS_INSTALL_DIR}/buildozer
wget https://github.com/bazelbuild/buildtools/releases/download/${BAZEL_BUILDTOOLS_VERSION}/unused_deps-linux-amd64 \
 -O ${BUILDTOOLS_INSTALL_DIR}/unused_deps

chmod +x ${BUILDTOOLS_INSTALL_DIR}/buildifier ${BUILDTOOLS_INSTALL_DIR}/buildozer ${BUILDTOOLS_INSTALL_DIR}/unused_deps

echo "bazel buildtools installed in ${BUILDTOOLS_INSTALL_DIR}. Ensure ${BUILDTOOLS_INSTALL_DIR} is on your PATH!" >&2
echo "to use the linter, run: ./script/lint.sh" >&2
