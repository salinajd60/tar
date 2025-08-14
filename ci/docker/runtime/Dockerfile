FROM ubuntu:22.04

# Install base dependencies.
RUN apt-get update \
  && apt-get install \
  --assume-yes \
  --no-install-recommends \
  curl \
  xz-utils \
  gdb \
  gdbserver \
  libatomic1 \
  libcap2-bin \
  pstack \
  unzip \
  dos2unix \
  net-tools \
  iproute2 \
  ethtool \
  ca-certificates \
  linux-tools-generic \
  jq \
  wget \
  host \
  libssl-dev \
  binutils-dev \
  heaptrack \
  software-properties-common

# Install gcloud cli
# (adapted from https://cloud.google.com/sdk/docs/install#deb )
RUN echo "deb [signed-by=/usr/share/keyrings/cloud.google.gpg] https://packages.cloud.google.com/apt cloud-sdk main" | \
  tee -a /etc/apt/sources.list.d/google-cloud-sdk.list && curl https://packages.cloud.google.com/apt/doc/apt-key.gpg | \
  gpg --dearmor -o /usr/share/keyrings/cloud.google.gpg && \
  apt-get update -y && \
  apt-get install google-cloud-cli -y

# Cleanup apt
RUN apt-get clean && \
  rm --recursive --force /var/lib/apt/lists/*

# Install clang-19
RUN wget https://apt.llvm.org/llvm.sh && \
  chmod u+x llvm.sh && \
  ./llvm.sh 19 all

# Download asan_symbolize.py
RUN curl https://raw.githubusercontent.com/llvm/llvm-project/main/compiler-rt/lib/asan/scripts/asan_symbolize.py > /usr/bin/asan_symbolize.py

# These tools require the 'cap_sys_ptrace' linux capability.
# We need to set the capability manually because we don't run the container as root and https://github.com/kubernetes/kubernetes/issues/56374
# prevents us setting the capability for non-root users through kubernetes.
RUN setcap cap_sys_ptrace=eip /usr/bin/pstack
RUN setcap cap_sys_ptrace=eip /usr/bin/gdb
RUN setcap cap_sys_ptrace=eip /usr/bin/gdbserver

# Replace perf.
RUN rm /usr/bin/perf && ln -s "/usr/lib/$(ls /usr/lib | grep linux-tools-5)/perf" /usr/bin/perf

# Set the environment variables for the data which Somnia requires.
ENV SOMNIA_ROOT_PATH="/files/data"

# Then add the staged static files.
RUN mkdir -p /files/data
ADD stage/static /files/data
# Really docker ??
# https://stackoverflow.com/questions/51115856/docker-failed-to-export-image-failed-to-create-image-failed-to-get-layer
RUN true
ADD stage/dynamic /files/data

# And create a symlink for the somnia binary.
RUN ln -s /files/data/somnia /files/somnia

# Create a symlink in the symbols directory - required for antithesis builds
RUN mkdir -p /symbols && \
    ln -s /files/data/somnia /symbols/somnia

# And print what has been staged.
RUN find /files -print

WORKDIR /files
ENTRYPOINT ["/files/somnia"]