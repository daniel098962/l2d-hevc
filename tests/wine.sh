#!/bin/sh
# 在 Wine 裡測 dist/l2d-hevc.exe（沒有顯示卡，只測得到 libx265；NVENC、AMF、Media Foundation 要在 Windows 實機測）
set -e
cd "$(dirname "$0")/.."
docker image inspect l2d-hevc-wine >/dev/null 2>&1 || docker build --platform linux/amd64 -q -t l2d-hevc-wine -f tests/wine.Dockerfile tests
docker run --rm -i --platform linux/amd64 -v "$PWD/dist:/dist:ro" l2d-hevc-wine sh <<'X'
export WINEDEBUG=-all WINEPREFIX=/tmp/w LANG=C.UTF-8
mkdir -p "/tmp/測試 資料夾" && cd "/tmp/測試 資料夾"
wineboot -i >/dev/null 2>&1
EXE=/dist/l2d-hevc.exe
ffmpeg -v error -y -f lavfi -i testsrc2=s=640x360:r=30:d=1 -f lavfi -i sine=d=1 -pix_fmt yuv420p -c:v libx264 -crf 10 -color_range tv -colorspace bt709 -color_primaries bt709 -color_trc bt709 -c:a aac "輸入.mp4"
ok() { echo "通過：$1"; }; no() { echo "失敗：$1"; exit 1; }
wine $EXE version
wine $EXE probe 640 360 30 || no probe
wine $EXE encode "輸入.mp4" "輸出 影片.mp4" | tail -2
ffprobe -v error -show_entries stream=codec_name,codec_tag_string,profile,pix_fmt,color_range,color_space,nb_frames,width,height -of compact "輸出 影片.mp4"
[ "$(ffprobe -v error -select_streams v -show_entries stream=codec_name,codec_tag_string,nb_frames -of csv=p=0 "輸出 影片.mp4")" = hevc,hvc1,30 ] && ok "中文檔名、30 格、hvc1" || no 輸出
a=$(ffmpeg -v error -i "輸入.mp4" -map 0:a -c copy -f md5 -); b=$(ffmpeg -v error -i "輸出 影片.mp4" -map 0:a -c copy -f md5 -)
[ "$a" = "$b" ] && ok "聲音位元組相同" || no 聲音
ffmpeg -v error -i "輸出 影片.mp4" -i "輸入.mp4" -lavfi '[0:v][1:v]psnr=stats_file=-' -f null - | awk '{split($6,p,":"); if(min==""||p[2]+0<min) min=p[2]+0} END{print "最差一格 PSNR",min; exit !(min>38)}' && ok 畫質 || no 畫質
wine $EXE encode "輸入.mp4" "輸出 影片.mp4" 2>/dev/null >&2 && no 覆蓋 || ok "不覆蓋既有檔案"
head -c 30000 "輸入.mp4" > "壞.mp4"
wine $EXE encode "壞.mp4" "x.mp4" 2>/dev/null >&2 && no 壞檔 || { [ ! -e x.mp4 ] && ok "壞檔會失敗、不留殘檔"; }
wine $EXE encode "輸入.mp4" y.mp4 --encoder nvenc 2>/dev/null >&2 && no nvenc || { [ ! -e y.mp4 ] && ok "沒有顯示卡時 nvenc 會失敗、不留殘檔"; }
wine $EXE encode a b --quality 99 2>/dev/null >&2; [ $? = 2 ] && ok "參數錯誤是 2" || no 參數
X
