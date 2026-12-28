# 交叉編譯 Windows x64 的 l2d-hevc.exe（./build.sh 會用到）
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates git make cmake nasm pkg-config gcc libc6-dev diffutils xz-utils \
    gcc-mingw-w64-x86-64-posix g++-mingw-w64-x86-64-posix binutils-mingw-w64-x86-64 && rm -rf /var/lib/apt/lists/*
