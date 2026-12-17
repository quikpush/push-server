#!/usr/bin/env bash

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

fail()
{
    echo "An error occurred in the previous command!"
    read -p "Press [Enter] key to continue..."
    exit 1
}

# Use VCPKG_ROOT when it points at an existing vcpkg checkout. Otherwise fall back to a
# local clone in vcpkg/ at the repository root, cloning and bootstrapping it on first use.
if [ -n "$VCPKG_ROOT" ] && [ -f "$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" ]; then
    echo "Using vcpkg from VCPKG_ROOT: \"$VCPKG_ROOT\""
else
    LOCAL_VCPKG="$SCRIPT_DIR/vcpkg"
    VCPKG_URL="https://github.com/microsoft/vcpkg.git"
    if [ -n "$VCPKG_ROOT" ]; then
        echo "WARNING: VCPKG_ROOT is set to \"$VCPKG_ROOT\" but no vcpkg checkout was found there."
    else
        echo "VCPKG_ROOT is not set."
    fi

    if [ -d "$LOCAL_VCPKG/.git" ]; then
        echo "Using the local vcpkg clone in \"$LOCAL_VCPKG\""
    else
        echo "Cloning vcpkg from $VCPKG_URL into \"$LOCAL_VCPKG\""
        git clone "$VCPKG_URL" "$LOCAL_VCPKG" || fail
    fi
    if [ ! -x "$LOCAL_VCPKG/vcpkg" ]; then
        "$LOCAL_VCPKG/bootstrap-vcpkg.sh" -disableMetrics || fail
    fi

    export VCPKG_ROOT="$LOCAL_VCPKG"
fi

# Git LFS is not needed to build yet, so a missing install only warns.
if ! git lfs version > /dev/null 2>&1; then
    echo "WARNING: Git LFS is not installed. Binary files in this repository will be pointer files."
    echo "         Install it (for example: sudo apt install git-lfs), then run: git lfs install && git lfs pull"
fi

cmake -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
    -S "$SCRIPT_DIR" -B "$SCRIPT_DIR/build" || fail
