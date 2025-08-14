# Python tools

The `/py` folder contains a collection of Python tools relevant to Somnia.

We use [`uv`](https://docs.astral.sh/uv) to manage Python versions, virtual environments, and dependencies.

This functionality is mostly hidden behind a [shebang](#script-shebangs) to run whatever script you want

## Usage

Run your script directly with `./<path/to/script.py> <script args>`. This will run it in the
Take a look in `./py/scripts` for what scripts are available.

If you want to access `uv`, you can use the convenience script `./py/uv.sh` which ensures the project is set to `./py` (rather than relying on your current working directory). Run `./py/uv.sh --help` for more information on usage.

## Setup

Setup should be automatic the first time you run a script by running `./py/setup_uv.sh`.

Look at the source of `./py/setup_uv.sh` for more information on how setup is carried out.

## Adding/removing dependencies

You can add/remove dependencies using `uv`, for example:
- `./py/uv.sh add web3` adds web3 to dependencies.
- `./py/uv.sh remove web3` removes web3 from dependencies

For more information, consult the `uv` documentation on dependencies [here](https://docs.astral.sh/uv/concepts/projects/dependencies/).

## Editor support

You may have to make your editor aware of the virtual environment to get useful IDE integration for Python.

In VSCode, you can hit Ctrl+P and run `>Python: Select Interpreter`, and then type in the path to the Python binary in the virtual environment (`./py/.venv/bin/python3`).

## Script shebangs

If you look at the shebang for any of the files in `./py/scripts`, you'll see shebang like the one below:

> `#!/usr/bin/env -S bash -c '$(dirname "$0")/../run.sh "$0" "$@"'`

This one-liner will run the script with `./py/run.sh` no matter where you working directory is. Note that when implementing your own scripts, be careful to include the correct number of `../` (for example, the scripts in `./py/scripts/thinkpol` has `../../`).
