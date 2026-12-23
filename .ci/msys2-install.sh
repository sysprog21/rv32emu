#!/usr/bin/env bash

# Install the Windows (MSYS2) build dependencies.
#
# This runs inside the MSYS2 shell that msys2/setup-msys2 prepares, after it
# has synced the package databases. The build tools come from the MSYS
# environment; the compiler must match the active MSYSTEM, so it is named
# through MINGW_PACKAGE_PREFIX.

set -e -u -o pipefail

if [ -z "${MINGW_PACKAGE_PREFIX:-}" ]; then
    echo "ERROR: MINGW_PACKAGE_PREFIX is unset; run this from an MSYS2 MINGW/CLANG shell" >&2
    exit 1
fi

pacman -S --needed --noconfirm \
    make \
    git \
    bc \
    diffutils \
    which \
    curl \
    wget \
    python \
    "${MINGW_PACKAGE_PREFIX}-clang" \
    "${MINGW_PACKAGE_PREFIX}-llvm-tools"

# llvm-objdump (from llvm-tools) is used by the workflow's "Check DLL
# dependencies" step. Checking it here makes a missing tool fail at install
# time with a clear message.
MISSING=
for tool in make bc diff clang llvm-objdump; do
    command -v "${tool}" > /dev/null || MISSING="${MISSING} ${tool}"
done
if [ -n "${MISSING}" ]; then
    echo "ERROR: not found in PATH after install:${MISSING}" >&2
    exit 1
fi
