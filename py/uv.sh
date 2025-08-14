#!/bin/bash
# A simple wrapper that ensure you run uv with this project set
py_folder="$(dirname "$0")"
uv --project "$py_folder" "$@"