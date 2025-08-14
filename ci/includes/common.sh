#!/usr/bin/env bash

function isInCI() {
  # BUILD_CI="true" in our jobs.
  [[ -n ${BUILD_CI+x} ]]
}

function hasStagedFiles {
    ! git diff-index --quiet --cached HEAD --
}

function hasLocalChangedFiles {
    ! git diff-files --quiet
}

function createBuildVersion {
    base_tag="somnia-$(git rev-parse HEAD | head -c 15)"
    
    if isInCI; then
        # This is built in CI, so it's an official release. Use the base tag.
        echo $base_tag
    else
        # This is built locally, so we need to stick a local suffix on the build version.
        if hasStagedFiles || hasLocalChangedFiles; then
            # Use dirty to show that this build has changes from the commit hash.
            echo "$base_tag-dirty-local-$(date +%s)"
        else
            # Build is from a clean repo, so we just add a local tag.
            echo "$base_tag-local-$(date +%s)"
        fi
    fi
}

function createScaleTestVersion {
    # We want every scale test to use a new tag so that the Docker upload script works.
    base_tag="somnia-$(git rev-parse HEAD | head -c 15)"
    echo "$base_tag-scaletest-$(date +%s)"
}

if ! isInCI; then
    export DOCKER_BUILDKIT=1
    export BUILDX_NO_DEFAULT_ATTESTATIONS=1
fi

export BUILDKIT_PROGRESS=plain
