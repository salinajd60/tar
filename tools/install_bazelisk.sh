#!/usr/bin/env bash

set -e -u -x -o pipefail

cd "$(dirname "$0")/../"

BAZELISK_VERSION="v1.20.0"
BAZELISK_INSTALL_DIR="${HOME}/.local/bin"
BAZELISK_INSTALL_PATH="${BAZELISK_INSTALL_DIR}/bazel"
mkdir -p "${BAZELISK_INSTALL_DIR}"

wget --output-document "${BAZELISK_INSTALL_PATH}" \
  "https://github.com/bazelbuild/bazelisk/releases/download/${BAZELISK_VERSION}/bazelisk-linux-amd64"
chmod +x "${BAZELISK_INSTALL_PATH}"

export PATH="${BAZELISK_INSTALL_DIR}:${PATH}"
echo "bazelisk installed as ${BAZELISK_INSTALL_PATH}. Ensure ${BAZELISK_INSTALL_DIR} is on your PATH to avoid redownloading bazelisk in the future!" >&2
