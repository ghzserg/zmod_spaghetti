#!/usr/bin/env bash
# (C) 2026 ghzserg https://github.com/ghzserg/zmod
# SPDX-License-Identifier: AGPL-3.0-only
set -euo pipefail

archive=${1:?SDK archive required}
arch=${2:-mips}
case "$arch" in
  mips) platform=mips-x2600 ;;
  arm) platform=arm-ad5m ;;
  *) echo "Unsupported architecture: $arch" >&2; exit 1 ;;
esac
project=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$project"
mkdir -p deps models build dist stage

source ci/versions.sh

if [[ ! -f deps/ncnn/CMakeLists.txt ]]; then
  git init -q deps/ncnn
  git -C deps/ncnn remote add origin https://github.com/Tencent/ncnn.git
  git -C deps/ncnn fetch --depth 1 origin "$NCNN_SHA"
  git -C deps/ncnn checkout -q --detach FETCH_HEAD
fi
if [[ -d deps/ncnn/.git ]]; then
  test "$(git -C deps/ncnn rev-parse HEAD)" = "$NCNN_SHA"
fi

for path in models/{standard,light}.{param,bin} build/bench-host/spaghetti-bench; do
  [[ -s "$path" ]] || { echo "Missing cached host asset: $path" >&2; exit 1; }
done
build/bench-host/spaghetti-bench models/standard.param models/standard.bin 3
build/bench-host/spaghetti-bench --light models/light.param models/light.bin 3

sdk_dir=$(mktemp -d)
trap 'rm -rf "$sdk_dir"' EXIT
tar -xzf "$archive" -C "$sdk_dir"
relocator=$(find "$sdk_dir" -type f -name relocate-sdk.sh -print -quit)
if [[ -n "$relocator" ]]; then
  sdk_root=$(dirname "$relocator")
  (cd "$sdk_root" && sh ./relocate-sdk.sh)
else
  sdk_root=$sdk_dir
fi
if [[ -f "$sdk_root/environment-setup" ]]; then
  source "$sdk_root/environment-setup"
fi
compiler=$(find "$sdk_root" \( -type f -o -type l \) -name '*-gcc' -path '*/bin/*' -print -quit)
[[ -n "$compiler" ]] || { echo 'Cross compiler not found' >&2; exit 1; }
export CC="$compiler" CXX="${compiler%gcc}g++"
export PATH="$(dirname "$compiler"):$PATH"
sysroot=$("$CC" -print-sysroot)
[[ -d "$sysroot" ]] || { echo "Sysroot not found: $sysroot" >&2; exit 1; }
[[ $("$CC" -dumpmachine) == "$arch"* ]] || { echo "Expected $arch toolchain" >&2; exit 1; }
echo "Target: $("$CC" -dumpmachine), sysroot: $sysroot"

cat > build/${arch}-toolchain.cmake <<EOF
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR $arch)
set(CMAKE_C_COMPILER "$CC")
set(CMAKE_CXX_COMPILER "$CXX")
set(CMAKE_SYSROOT "$sysroot")
set(CMAKE_FIND_ROOT_PATH "$sysroot")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE BOTH)
EOF

# Cortex-A7: NEON и VFPv4; GCC требует формат IEEE FP16 для intrinsics, модель остаётся FP32.
arm_options=()
if [[ "$arch" == arm ]]; then
  cat >> build/${arch}-toolchain.cmake <<'EOF'
set(CMAKE_C_FLAGS_INIT "-mcpu=cortex-a7 -mfloat-abi=hard -mfpu=neon-vfpv4 -mfp16-format=ieee")
set(CMAKE_CXX_FLAGS_INIT "-mcpu=cortex-a7 -mfloat-abi=hard -mfpu=neon-vfpv4 -mfp16-format=ieee")
EOF
  arm_options=(-DNCNN_VFPV4=OFF)
fi

cmake -S deps/ncnn -B build/ncnn-${arch} \
  -DCMAKE_TOOLCHAIN_FILE="$project/build/${arch}-toolchain.cmake" \
  "${arm_options[@]}" \
  -DCMAKE_BUILD_TYPE=Release -DNCNN_VULKAN=OFF -DNCNN_OPENMP=OFF \
  -DNCNN_BUILD_TOOLS=OFF -DNCNN_BUILD_EXAMPLES=OFF \
  -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF \
  -DCMAKE_INSTALL_PREFIX="$project/build/ncnn-${arch}-install"
cmake --build build/ncnn-${arch} -j"$(nproc)"
cmake --install build/ncnn-${arch}
cmake -S . -B build/bench-${arch} \
  -DCMAKE_TOOLCHAIN_FILE="$project/build/${arch}-toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$project/build/ncnn-${arch}-install"
cmake --build build/bench-${arch} --target spaghetti-standard -j"$(nproc)"
"${compiler%gcc}strip" build/bench-${arch}/spaghetti-standard

# Только рабочая программа, модель и обязательные лицензии.
rm -rf "stage/$platform"
mkdir -p "stage/$platform"
cp "build/bench-${arch}/spaghetti-standard" models/{standard,light}.{param,bin} "stage/$platform/"
cp LICENSE NOTICE licenses/LICENSE-*.txt licenses/LICENSE-PrintGuard.md "stage/$platform/"
cp LICENSE "stage/$platform/AGPL-3.0.txt"
printf '{"project_name":"zmod_spaghetti","project_owner":"ghzserg","version":"%s","asset_name":"spaghetti-%s.zip"}\n' "$(cat VERSION)" "$platform" > "stage/$platform/release_info.json"
rm -f "dist/spaghetti-$platform.zip"
(cd "stage/$platform" && zip -q "$project/dist/spaghetti-$platform.zip" *)
unzip -t "dist/spaghetti-$platform.zip"
