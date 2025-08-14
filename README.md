# Somnia

Somnia is an EVM-based L1 blockchain, optimised for throughput.

## Codebase

Somnia is a C++ 23 codebase which uses the Bazel build system.

## Linux Setup

This doc is a guide to setting up a Linux workstation (or WSL) running on Ubuntu 22.04 for developing on Somnia. It assumes minimal prior setup.

### Core Dev Installations

The following are installations required to start building and developing on Somnia.

1. Install Bazelisk. We highly recommend using Bazelisk over standard Bazel to ensure that your system is always on the correct version of Bazel and Clang.

```
  ./tools/install_bazelisk.sh
```

2. Install additional Bazel buildtools. This is required to run our linter script, among other things.

```
  ./tools/install_buildtools.sh
```

+ **Ensure that "$HOME/.local/bin" is on your path**. This should be default on most Linux distributions, but if not you can add the following line at the end of your `~/.bashrc` file:

```
  export PATH="${HOME}/.local/bin:${PATH}"
```


3. Install remaining code dependencies.

```
  sudo ./tools/install_dependencies.sh
```

4. In order to run our integration test, you need to setup some sys variables.

```
  sudo ./tools/setup_sys.sh
```

5. You are good to go! To verify that everything's been set up correctly, try running our integration test.

```
  bazel test //somnia/node:node_test
```

N.B. You may need to restart your shell to pick up changes to `PATH`.

If your run is successful, you should see the following:

```
INFO: Analyzed target //somnia/node:node_test (0 packages loaded, 0 targets configured).
INFO: Found 1 test target...
Target //somnia/node:node_test up-to-date:
  bazel-bin/somnia/node/node_test
INFO: Elapsed time: 6.894s, Critical Path: 6.66s
INFO: 2 processes: 1 internal, 1 linux-sandbox.
INFO: Build completed successfully, 2 total actions
//somnia/node:node_test                                                  PASSED in 236.6s

Executed 1 out of 1 test: 1 test passes.
There were tests whose specified size is too big. Use the --test_verbose_timeout_warnings command line option to see which ones these are.
````

## Release process

Somnia at the moment does not make use of Git's repository releases. Instead releases are triggered manually via a [GitHub Actions workflow](https://github.com/somnia-chain/somnia/actions/workflows/release.yml), which publishes a docker image as well as a server binary to GCP. 

Please refer to the [release gates docs](docs/release_gates.md) for best practices on rolling out new releases to the Somnia Mainnet.
