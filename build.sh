#!/bin/sh
# 編出 dist/l2d-hevc.exe。只需要 Docker；原始碼從 versions.env 寫的官方位置下載並核對提交編號。
set -e
cd "$(dirname "$0")"
VERSION="$(cat VERSION)"
docker build -q -t l2d-hevc-build . >/dev/null
docker volume create l2d-hevc-work >/dev/null
mkdir -p dist
docker run --rm -e VERSION="$VERSION" -v "$PWD:/repo:ro" -v "$PWD/dist:/dist" -v l2d-hevc-work:/work l2d-hevc-build sh /repo/build-inside.sh
