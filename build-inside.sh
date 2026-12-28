#!/bin/sh
# 在 Docker 裡執行（build.sh）
set -e
. /repo/versions.env
export SOURCE_DATE_EPOCH=1798416000
T=x86_64-w64-mingw32
P=/work/prefix
J=$(( $(nproc) > 8 ? 8 : $(nproc) ))
mkdir -p "$P/include" "$P/lib/pkgconfig"
get() { # 名稱 網址 標籤 提交
  if [ "$(git -C "/work/$1" rev-parse HEAD 2>/dev/null)" != "$4" ]; then
    rm -rf "/work/$1"
    git -c advice.detachedHead=false clone -q --depth 1 --branch "$3" "$2" "/work/$1"
  fi
  [ "$(git -C "/work/$1" rev-parse HEAD)" = "$4" ] || { echo "$1 的提交編號不符"; exit 1; }
}
get x265 "$X265_URL" "$X265_TAG" "$X265_COMMIT"
get nvcodec "$NVCODEC_URL" "$NVCODEC_TAG" "$NVCODEC_COMMIT"
get amf "$AMF_URL" "$AMF_TAG" "$AMF_COMMIT"
get ffmpeg "$FFMPEG_URL" "$FFMPEG_TAG" "$FFMPEG_COMMIT"

if [ ! -f "$P/lib/libx265.a" ]; then
  cat > /work/mingw.cmake <<X
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER $T-gcc-posix)
set(CMAKE_CXX_COMPILER $T-g++-posix)
set(CMAKE_RC_COMPILER $T-windres)
set(CMAKE_ASM_NASM_COMPILER nasm)
X
  cmake -S /work/x265/source -B /work/x265-build -DCMAKE_TOOLCHAIN_FILE=/work/mingw.cmake -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$P" -DENABLE_SHARED=OFF -DENABLE_CLI=OFF -DHIGH_BIT_DEPTH=OFF >/work/x265.log 2>&1 || { tail -40 /work/x265.log; exit 1; }
  { cmake --build /work/x265-build -j "$J" && cmake --install /work/x265-build; } >>/work/x265.log 2>&1 || { tail -40 /work/x265.log; exit 1; }
fi
make -s -C /work/nvcodec install PREFIX="$P" >/dev/null
rm -rf "$P/include/AMF" && cp -r /work/amf/amf/public/include "$P/include/AMF"

FLAGS="--enable-gpl --enable-libx265 --disable-autodetect --enable-ffnvcodec --enable-nvenc --enable-amf --enable-mediafoundation
 --disable-everything --disable-programs --disable-doc --disable-network --disable-avdevice --disable-avfilter --disable-swresample --disable-debug
 --enable-encoder=hevc_nvenc,hevc_amf,hevc_mf,libx265 --enable-decoder=h264 --enable-parser=h264,hevc,aac,opus
 --enable-demuxer=mov --enable-muxer=mp4 --enable-protocol=file --enable-bsf=extract_extradata,hevc_mp4toannexb,h264_mp4toannexb"
if [ ! -f "$P/lib/libavcodec.a" ] || [ "$(cat /work/ffmpeg.flags 2>/dev/null)" != "$FLAGS" ]; then
  mkdir -p /work/ffmpeg-build && cd /work/ffmpeg-build
  export PKG_CONFIG_LIBDIR="$P/lib/pkgconfig"
  /work/ffmpeg/configure --prefix="$P" --arch=x86_64 --target-os=mingw32 --cross-prefix=$T- --cc=$T-gcc-posix --cxx=$T-g++-posix \
    --pkg-config=pkg-config --pkg-config-flags=--static --enable-static --disable-shared $FLAGS \
    --extra-cflags="-I$P/include" --extra-ldflags="-L$P/lib -static" >/work/ffmpeg.log 2>&1 || { tail -30 /work/ffmpeg.log; tail -30 ffbuild/config.log; exit 1; }
  { make -j "$J" && make install; } >>/work/ffmpeg.log 2>&1 || { tail -40 /work/ffmpeg.log; exit 1; }
  printf %s "$FLAGS" > /work/ffmpeg.flags
fi
export PKG_CONFIG_LIBDIR="$P/lib/pkgconfig"
$T-g++-posix -x c -std=c17 -municode -O2 -Wall -Wextra -DL2D_HEVC_VERSION="\"$VERSION\"" -I"$P/include" -c /repo/src/main.c -o /work/main.o
# x265.pc 會要求動態的 libgcc_s：拿掉，改用靜態的
LIBS="$(pkg-config --static --libs libavformat libavcodec libswscale libavutil | sed 's/-lgcc_s//g')"
# shellcheck disable=SC2086
$T-g++-posix -municode -static -static-libgcc -static-libstdc++ -s -o /work/l2d-hevc.exe /work/main.o $LIBS
# 只能用 Windows 內建的 DLL，否則使用者的電腦打不開
BAD="$($T-objdump -p /work/l2d-hevc.exe | awk '/DLL Name/{print tolower($3)}' | grep -vxE '(advapi32|kernel32|user32|bcrypt|ole32|msvcrt|mfplat|shell32|strmiids|api-ms-win-.*)\.dll' || true)"
[ -z "$BAD" ] || { echo "需要額外的 DLL：$BAD"; exit 1; }
cp /work/l2d-hevc.exe /dist/l2d-hevc.exe
sha256sum /dist/l2d-hevc.exe
ls -l /dist/l2d-hevc.exe
echo "DLL："; $T-objdump -p /dist/l2d-hevc.exe | grep 'DLL Name' | sort -u
