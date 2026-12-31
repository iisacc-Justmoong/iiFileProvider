#!/usr/bin/env bash
set -euo pipefail
source_dir="$(CDPATH= cd -P -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
sdk_root="${IISDK_PREFIX_ROOT:-$HOME/.local/SDK}"
prefix="${INSTALL_PREFIX:-$sdk_root/iiFileProvider}"
build_dir="$source_dir/build"
config="${IISDK_CONFIGURATION:-Release}"
dependencies="${CMAKE_PREFIX_PATH:-}"
for module in iiSDKCore; do
    dependencies="${dependencies:+$dependencies;}$sdk_root/$module"
done
unset CPATH CPLUS_INCLUDE_PATH C_INCLUDE_PATH LIBRARY_PATH DYLD_LIBRARY_PATH DYLD_FRAMEWORK_PATH
cmake -S "$source_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE="$config" -DBUILD_TESTING=ON \
    -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_PREFIX_PATH="$dependencies" \
    -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF \
    -DCMAKE_CXX_SCAN_FOR_MODULES=OFF -DCMAKE_INSTALL_RPATH_USE_LINK_PATH=ON \
    -DIIFILEPROVIDER_BUILD_CORE_IO=ON -DIIFILEPROVIDER_NATIVE_STATIC=OFF "$@"
cmake --build "$build_dir" --config "$config" --parallel "${BUILD_JOBS:-${CMAKE_BUILD_PARALLEL_LEVEL:-2}}"
if grep -Eq '^BUILD_TESTING:[^=]+=(ON|TRUE|YES|1)$' "$build_dir/CMakeCache.txt"; then
    ctest --test-dir "$build_dir" -C "$config" --output-on-failure --no-tests=error
fi
cmake --install "$build_dir" --config "$config" --prefix "$prefix"
