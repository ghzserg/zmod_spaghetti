#!/usr/bin/env bash
# (C) 2026 ghzserg https://github.com/ghzserg/zmod
# SPDX-License-Identifier: AGPL-3.0-only
set -euo pipefail

project=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
cd "$project"
mkdir -p deps models build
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

# Загружаем зафиксированные веса, метаданные и лицензии.
python3 -m venv build/pnnx-venv
build/pnnx-venv/bin/pip install --disable-pip-version-check \
  pnnx==20261020 onnx 'onnxruntime==1.32.0' 'Pillow==12.3.0' 'numpy==2.5.5'
build/pnnx-venv/bin/python - <<'PY'
import sys
from pathlib import Path
import onnx
sys.path.insert(0, 'ci')
from model_assets import asset
for detector in ('standard', 'light'):
    directory = Path('models') / detector
    for name in ('model.onnx', 'metadata.json', 'LICENSE.md', 'AGPL-3.0.txt'):
        asset(directory, name)
    assert (directory / 'LICENSE.md').read_bytes() == Path('licenses/LICENSE-PrintGuard.md').read_bytes()
    assert (directory / 'AGPL-3.0.txt').read_bytes() == Path('LICENSE').read_bytes()
    model = onnx.load(directory / 'model.onnx')
    print(detector, 'ONNX outputs:', [o.name for o in model.graph.output])
    # Оставляем первый выход вероятности, как в оригинальном PrintGuard.
    onnx.utils.extract_model(str(directory / 'model.onnx'), f'models/{detector}.onnx',
                             [model.graph.input[0].name], [model.graph.output[0].name])
PY
build/pnnx-venv/bin/pnnx models/standard.onnx 'inputshape=[1,3,224,224]' \
  fp16=0 ncnnparam=models/standard.param ncnnbin=models/standard.bin
build/pnnx-venv/bin/pnnx models/light.onnx 'inputshape=[1,3,256,256]' \
  fp16=0 ncnnparam=models/light.param ncnnbin=models/light.bin

# Проверяем конвертированную модель на хосте до сборки под MIPS.
cmake -S deps/ncnn -B build/ncnn-host -DCMAKE_BUILD_TYPE=Release \
  -DNCNN_VULKAN=OFF -DNCNN_OPENMP=OFF -DNCNN_BUILD_TOOLS=OFF \
  -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF \
  -DCMAKE_INSTALL_PREFIX="$project/build/ncnn-host-install"

cmake --build build/ncnn-host -j"$(nproc)"
cmake --install build/ncnn-host
cmake -S . -B build/bench-host -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$project/build/ncnn-host-install"
cmake --build build/bench-host -j"$(nproc)"
ctest --test-dir build/bench-host --output-on-failure
build/bench-host/spaghetti-bench models/standard.param models/standard.bin 3
build/bench-host/spaghetti-bench --light models/light.param models/light.bin 3


build/pnnx-venv/bin/python tests/compare_standard.py
build/pnnx-venv/bin/python tests/compare_standard.py light
