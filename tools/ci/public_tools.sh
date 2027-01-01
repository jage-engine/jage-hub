#!/usr/bin/env bash
# Installs what the public workflows build with (.github/workflows): the versions written here and in public_cmake.txt, and no others.
# Usage: public_tools.sh linux | windows; appends CMake's folder to the file GITHUB_PATH names. On Windows the file GITHUB_ENV also gets VCVARS, Visual
# Studio's batch file, and LLVM, the folder of the compiler the engine's releases are built with (jage-engine, .github/workflows/release.yml).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
# Ubuntu 24.04 keeps the newest update of a package alone: a line whose version it no longer offers is renewed by hand
PACKAGES=(
    clang=1:18.0-59~exp2
    clang-18=1:18.1.3-1ubuntu1
    libvulkan1=1.3.275.0-1build1
    lld=1:18.0-59~exp2
    lld-18=1:18.1.3-1ubuntu1
    mesa-vulkan-drivers=25.2.8-0ubuntu0.24.04.5
    ninja-build=1.11.1-2
    openbox=3.6.1-12build5
    python3-venv=3.12.3-0ubuntu2.1
    x11-utils=7.7+6build2
    xvfb=2:21.1.12-1ubuntu1.9
)
stop() { echo "public_tools: $*" >&2; exit 1; }
tries() {
    local try
    for try in 1 2 3; do
        "$@" && return 0
        [ "$try" = 3 ] || sleep 30
    done
    return 1
}
cmake_of() {
    tries "$1" -X utf8 -m pip install --quiet --disable-pip-version-check --only-binary :all: --require-hashes -r "$HERE/public_cmake.txt" || stop "PyPI gave no CMake of the version and hashes in public_cmake.txt"
    "$1" -X utf8 -c 'import cmake; print(cmake.CMAKE_BIN_DIR)' >> "$GITHUB_PATH"
}

case "${1:-}" in
    linux)
        tries sudo apt-get update -qq -o APT::Update::Error-Mode=any || stop "a package list was not loaded"
        for package in "${PACKAGES[@]}"; do
            apt-cache madison "${package%%=*}" | awk '{ print $3 }' | grep -xF "${package#*=}" > /dev/null || stop "Ubuntu no longer offers ${package%%=*} ${package#*=}: its line in public_tools.sh is renewed by hand"
        done
        tries sudo apt-get install -y -qq "${PACKAGES[@]}" || stop "the packages were not installed"
        venv=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/public-cmake.XXXXXX")
        python3 -X utf8 -m venv "$venv"
        cmake_of "$venv/bin/python"
        ;;
    windows)
        cmake_of python
        studio=$("/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" -latest -property installationPath)
        printf 'VCVARS=%s\\VC\\Auxiliary\\Build\\vcvars64.bat\n' "$studio" >> "$GITHUB_ENV"
        llvm=clang+llvm-23.1.3-x86_64-pc-windows-msvc
        cd "$RUNNER_TEMP"
        tries curl -sSfL -o llvm.tar.zst "https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.3/${llvm/+/%2B}.tar.zst" || stop "the compiler was not loaded"
        echo "7e69dc07a4536b79ff24a651a2611990bf8eaab17ea560f1092707c4f31ba01d  llvm.tar.zst" | sha256sum -c - || stop "the compiler's archive is another file"
        mkdir llvm
        zstd -dc --long=31 llvm.tar.zst | tar -xf - -C llvm --strip-components=1 --wildcards "$llvm/bin/*" "$llvm/lib/clang/*"
        rm llvm.tar.zst
        printf 'LLVM=%s\n' "$(cygpath -w "$PWD/llvm/bin")" >> "$GITHUB_ENV"
        ;;
    *) stop "say linux or windows" ;;
esac
