#!/bin/sh
# 打包編出 dist/l2d-hevc.exe 的完整原始碼（GPL 要求和執行檔一起提供）：dist/l2d-hevc-<版本>-source.tar.xz
set -e
cd "$(dirname "$0")"
VERSION="$(cat VERSION)"
docker run --rm -v "$PWD:/repo:ro" -v "$PWD/dist:/dist" -v l2d-hevc-work:/work l2d-hevc-build sh -c '
  set -e
  N="l2d-hevc-'"$VERSION"'"; D="/tmp/$N"; mkdir -p "$D/upstream"
  cd /repo && cp -r src tests VERSION versions.env Dockerfile build.sh build-inside.sh source-bundle.sh README.md LICENSE "$D/"
  for r in ffmpeg x265 nvcodec amf; do
    git -C "/work/$r" status --porcelain --untracked-files=no | grep -q . && { echo "$r 被改過"; exit 1; }
    if [ "$r" = amf ]; then git -C /work/amf archive --prefix=amf/ HEAD amf/public/include LICENSE.txt | tar x -C "$D/upstream"
    else git -C "/work/$r" archive --prefix="$r/" HEAD | tar x -C "$D/upstream"; fi
  done
  tar --sort=name --owner=0 --group=0 --numeric-owner --mtime=@1798416000 -C /tmp -cJf "/dist/$N-source.tar.xz" "$N"
  ls -l "/dist/$N-source.tar.xz"'
