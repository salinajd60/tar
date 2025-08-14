#!/usr/bin/env bash

set -e -u -x -o pipefail

# Install LLVM 19
LLVM_DOWNLOAD_DIR="/tmp"
wget -O - https://apt.llvm.org/llvm-snapshot.gpg.key|sudo apt-key add -
wget https://apt.llvm.org/llvm.sh -P ${LLVM_DOWNLOAD_DIR}
chmod +x ${LLVM_DOWNLOAD_DIR}/llvm.sh
${LLVM_DOWNLOAD_DIR}/llvm.sh 19 all

apt update

# Install OpenSSL
apt-get install libssl-dev

# Install GMP
apt-get install libgmp3-dev

# Install Libuv
apt-get install libuv1-dev

# Install binutils.
apt-get install binutils-dev

# Install dw and bz2 for backtraces.
apt-get install libdw-dev libbz2-dev