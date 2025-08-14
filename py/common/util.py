import os
from pathlib import Path
import subprocess
import sys
import logging

logger = logging.getLogger(__name__)


def run_command(command):
    logger.info(f"> {command}")
    exit_code = os.system(command)
    if exit_code != 0:
        raise Exception(f"{command} failed with exit code {exit_code}")


def get_command_output(command):
    logger.info(f"> {command}")
    return subprocess.check_output(command, shell=True, text=True).strip()


def get_build_version() -> str:
    """Returns the current commit hash of the repo, with '-dirty' added to the end if there's anything notyet committed."""
    return subprocess.check_output(
        ["/bin/bash", "-c", f"source ci/includes/common.sh; createBuildVersion"],
        cwd=get_project_root(),
        text=True,
    ).strip()


def get_project_root() -> Path:
    """Returns the root of the somnia repository."""
    current_file_path = Path(__file__)
    return current_file_path.parent.parent.parent
