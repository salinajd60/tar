#!/bin/bash

set -e -x
cd "$(dirname "$0")"
SCRIPT_DIR=$(pwd)

mkdir -p .install
pushd .install
    # Download godbolt codebase if it does not exist.
    if [ ! -d "godbolt" ]; then
        echo "Downloading godbolt"
        wget https://github.com/compiler-explorer/compiler-explorer/archive/refs/tags/gh-12472.zip -O godbolt.zip
        unzip godbolt.zip
        mv compiler-explorer-gh-12472 godbolt
    fi

    # Remove all other configs.
    rm -rf godbolt/etc/config/*.properties

    # Then copy in the template properties folder.
    cp ../c++.defaults.properties.template godbolt/etc/config/c++.defaults.properties

    # Then replace the path to the compiler wrapper.
    sed -i "s|compiler.clang18.exe=replace_me|compiler.clang18.exe=${SCRIPT_DIR}/compile_wrapper.sh|g" \
        godbolt/etc/config/c++.defaults.properties

    # Copy in the default.
    cp ../default.cpp godbolt/examples/c++/default.cpp

    # Then go into the godbolt directory and run make, which builds and runs godbolt.
    pushd godbolt
        make
    pop

    # Godbolt is then available at http://localhost:10240/ (make prints this out).
    # In the godbolt command line arguments you can optionally pass:
    #
    # "-bazel_target=//somnia". This sets the Bazel target whose headers and command line arguments will be injected in. This defaults to //somnia.
    # "-bazel_config=release". This is the Bazel config whose CLI args will be used. This defaults to release.
popd