FROM --platform=amd64 ubuntu:22.04

# Tool versions
ENV LLVM_VERSION=19
ENV BAZEL_BUILDTOOLS_VERSION=v7.1.1

RUN apt-get update \
    # Initial dependencies
    && apt-get install -y \
        # we use libuv
        libuv1-dev \
        # dependencies for llvm.sh
        wget \
        software-properties-common \
        gnupg \
        # solc-select is a Python package
        python3 \
        binutils-dev \
        libssl-dev \
        libgmp3-dev \
        libdw-dev \
        libbz2-dev \
        git \
        docker.io \
        curl \
        rsync \
        gettext-base

# Install go.
ENV GO_VERSION=1.22.3
ENV GOROOT /usr/local/go
ENV GOPATH /go
ENV PATH /go/bin:$PATH:/usr/local/go/bin:$PATH
RUN mkdir -p ${GOPATH}/src ${GOPATH}/bin && \
    chown -R root:root $GOPATH && \
    chmod -R 777 $GOPATH
RUN curl -OL https://golang.org/dl/go${GO_VERSION}.linux-amd64.tar.gz && \
    tar -C /usr/local -xzf go${GO_VERSION}.linux-amd64.tar.gz && \
    rm go${GO_VERSION}.linux-amd64.tar.gz

# Install the gcloud SDK.
RUN curl https://packages.cloud.google.com/apt/doc/apt-key.gpg | gpg --dearmor -o /usr/share/keyrings/cloud.google.gpg && \
    echo "deb [signed-by=/usr/share/keyrings/cloud.google.gpg] https://packages.cloud.google.com/apt cloud-sdk main" | tee -a /etc/apt/sources.list.d/google-cloud-sdk.list && \
    apt-get update && \
    apt-get install -y google-cloud-cli

# Install LLVM with llvm.sh
RUN apt-get purge -y llvm && apt-get autoremove -y \
    && cd /tmp \
    && wget https://apt.llvm.org/llvm.sh \
    && chmod +x llvm.sh \
    # Install LLVM
    && ./llvm.sh $LLVM_VERSION all \
    # Link non-versioned tools
    && for bin in /usr/lib/llvm-$LLVM_VERSION/bin/*; do bin=$(basename $bin); if [ -f /usr/bin/$bin-$LLVM_VERSION ]; then ln -sf /usr/bin/$bin-$LLVM_VERSION /usr/bin/$bin; fi; done \
    # Link versioned tools
    && for bin in /usr/lib/llvm-$LLVM_VERSION/bin/*; do bin=$(basename $bin); ln -sf /usr/lib/llvm-$LLVM_VERSION/bin/$bin /usr/bin/$bin-$LLVM_VERSION; done

# Install Bazelisk
RUN wget https://github.com/bazelbuild/bazelisk/releases/download/v1.20.0/bazelisk-linux-amd64 && \
    chmod 755 bazelisk-linux-amd64 && \
    mv bazelisk-linux-amd64 /usr/bin/bazel

# Install Bazel buildtools
RUN wget https://github.com/bazelbuild/buildtools/releases/download/${BAZEL_BUILDTOOLS_VERSION}/buildifier-linux-amd64 -O /usr/local/bin/buildifier \
    && wget https://github.com/bazelbuild/buildtools/releases/download/${BAZEL_BUILDTOOLS_VERSION}/buildozer-linux-amd64 -O /usr/local/bin/buildozer \
    && wget https://github.com/bazelbuild/buildtools/releases/download/${BAZEL_BUILDTOOLS_VERSION}/unused_deps-linux-amd64 -O /usr/local/bin/unused_deps \
    && chmod +x /usr/local/bin/buildifier /usr/local/bin/buildozer /usr/local/bin/unused_deps
