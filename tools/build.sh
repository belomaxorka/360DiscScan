#!/usr/bin/env bash
set -euo pipefail

source_dir=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
build_dir=${DISCSCAN_BUILD_DIR:-"$source_dir/build"}
sdk_repo=${XSDK_REPO:-"$HOME/xsdk"}
toolchain=${XSDK_TOOLCHAIN:-"$HOME/xsdk-gcc"}
sdk_revision=9e6de98f6b5d737bce0fecd2864edae94bdd2637
patch_file="$source_dir/tools/app-local-log.patch"
patch_digest=$(sha256sum "$patch_file" | cut -c1-12)
jobs=${DISCSCAN_JOBS:-8}

mkdir -p "$build_dir"
build_dir=$(cd "$build_dir" && pwd)
sdk="$build_dir/xsdk-${sdk_revision:0:12}-$patch_digest"
git -C "$sdk_repo" cat-file -e "$sdk_revision^{commit}"

if [[ ! -f "$sdk/.prepared" ]]; then
    mkdir -p "$sdk"
    git -C "$sdk_repo" archive "$sdk_revision" | tar -x -C "$sdk"
    patch -d "$sdk" -p1 < "$patch_file"
    touch "$sdk/.prepared"
fi

compiler="$toolchain/bin/powerpc-xsdk-elf-gcc"
if [[ $("$compiler" -dumpfullversion) != 15.3.0 ]]; then
    echo "Expected GCC 15.3.0 from the pinned xsdk toolchain." >&2
    exit 1
fi
build_id=$(
    cd "$source_dir"
    sha256sum CMakeLists.txt tools/build.sh tools/app-local-log.patch src/*.c src/*.h |
        sha256sum | cut -c1-12
)

cmake -S "$source_dir" -B "$build_dir/host" -G Ninja
cmake --build "$build_dir/host" --parallel "$jobs"
ctest --test-dir "$build_dir/host" --output-on-failure

make -C "$sdk" -j "$jobs" build/libxsdk.a TOOLCHAIN="$toolchain/bin/powerpc-xsdk-elf-"
cmake -S "$source_dir" -B "$build_dir/xbox" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$sdk/cmake/xsdk.cmake" -DXSDK_TOOLCHAIN="$toolchain" \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DDS_BUILD_ID="$build_id"
cmake --build "$build_dir/xbox" --parallel "$jobs"

printf 'Build %s | xsdk %s\n' "$build_id" "$sdk_revision"
sha256sum "$build_dir/xbox/default.xex" "$build_dir/xbox/raw_probe.xex"
