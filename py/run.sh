#!/usr/bin/env bash

set -e
project_root="$(dirname "$0")/.."

if [[ "$#" == "0" || "$1" == "--help" ]]; then
    echo "usage: $0 <path/to/script.py> <script args>"
    exit 0
fi


# Setup uv / the venv if they are missing.
if [ ! $(type -P uv) ]; then
    echo "Running py/setup_uv.sh..."
    "$project_root/py/setup_uv.sh"
fi

# Run the script using uv with the project set to the ./py folder, so dependencies and
# the common lib are available.
"$project_root/py/uv.sh" run "$@"

