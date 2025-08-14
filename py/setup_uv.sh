#!/usr/bin/env bash

set -e -x
cd "$(dirname "$0")/.."

# Ensure we have uv (Python package manager) installed
if [[ ! $(type -P uv) ]]; then
    # We don't have uv installed, so we set that up
    
    # Check we have pipx install
    if [[ ! $(type -P pipx) ]]; then
        # We don't have pipx installed, so we install it

        if [[ ! $(type -P apt-get) ]]; then
            echo "apt-get not found - you'll have to install uv yourself: https://docs.astral.sh/uv/ and run this script again."
            exit 1
        fi
        
        sudo apt-get install pipx
    fi
    
    # Install uv with pipx
    pipx install uv
fi

# Sync the project, this will:
# - create the virtual environment
# - install dependencies into this environment
./py/uv.sh sync

echo "All done!"