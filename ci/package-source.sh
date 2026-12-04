#!/usr/bin/env bash
# (C) 2026 ghzserg https://github.com/ghzserg/zmod
# SPDX-License-Identifier: AGPL-3.0-only
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."
project=$PWD
version=$(cat VERSION)
source ci/versions.sh
directory=$(mktemp -d)
trap 'rm -rf "$directory"' EXIT
root="$directory/zmod_spaghetti-$version"
mkdir -p "$root/deps/ncnn" "$root/models/standard" dist
git archive HEAD | tar -xf - -C "$root"
test "$(git -C deps/ncnn rev-parse HEAD)" = "$NCNN_SHA"
git -C deps/ncnn archive "$NCNN_SHA" | tar -xf - -C "$root/deps/ncnn"
cp models/standard/{model.onnx,metadata.json,LICENSE.md,AGPL-3.0.txt} "$root/models/standard/"
git rev-parse HEAD > "$root/SOURCE_COMMIT"
(cd "$root" && sha256sum models/standard/* > MODEL_SHA256SUMS)
rm -f "dist/zmod-spaghetti-source-$version.tar.gz"
tar -czf "$project/dist/zmod-spaghetti-source-$version.tar.gz" -C "$directory" "zmod_spaghetti-$version"
tar -tzf "dist/zmod-spaghetti-source-$version.tar.gz" >/dev/null
