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
# 原始畫格從標準輸入進去；用 cmd 的管線，和 App 一樣是 Windows 的管線
ffmpeg -v error -i "輸入.mp4" -map 0:v -f rawvideo -pix_fmt yuv420p in.yuv
wine $EXE raw 640 360 30 "原始.mp4" < in.yuv | tail -1
[ "$(ffprobe -v error -show_entries stream=codec_name,codec_tag_string,nb_frames,r_frame_rate,color_range,color_space -of csv=p=0 "原始.mp4")" = hevc,hvc1,tv,bt709,30/1,30 ] && ok "原始畫格：30 格、30 fps、色彩標記" || { ffprobe -v error -show_entries stream=codec_name,codec_tag_string,nb_frames,r_frame_rate,color_range,color_space -of csv=p=0 "原始.mp4"; no 原始畫格; }
ffmpeg -v error -i "原始.mp4" -i "輸入.mp4" -lavfi '[0:v][1:v]psnr=stats_file=-' -f null - | awk '{split($6,p,":"); if(min==""||p[2]+0<min) min=p[2]+0} END{print "最差一格 PSNR",min; exit !(min>38)}' && ok "原始畫格的畫質" || no "原始畫格的畫質"
head -c 1000000 in.yuv | wine $EXE raw 640 360 30 z.mp4 2>/dev/null >&2 && no 斷掉 || { [ ! -e z.mp4 ] && ok "畫格中途斷掉會失敗、不留殘檔"; }
wine $EXE raw 640 360 30 z.mp4 < /dev/null 2>/dev/null >&2 && no 空的 || { [ ! -e z.mp4 ] && ok "沒有畫格會失敗、不留殘檔"; }
# 間隔不固定：第 0、10、50 毫秒三格
{ for t in '\0\0\0\0\0\0\0\0' '\020\047\0\0\0\0\0\0' '\120\303\0\0\0\0\0\0'; do printf "$t"; head -c 345600 in.yuv; done; } > timed.yuv
wine $EXE raw 640 360 60 "時間.mp4" --timestamps < timed.yuv >/dev/null 2>&1
[ "$(ffprobe -v error -show_entries packet=pts_time -of csv=p=0 "時間.mp4" | tr -d ',' | tr '\n' ' ')" = "0.000000 0.010000 0.050000 " ] && ok "每格自己的時間" || { ffprobe -v error -show_entries packet=pts_time -of csv=p=0 "時間.mp4"; no "每格自己的時間"; }
head -c 345616 timed.yuv | wine $EXE raw 640 360 60 z.mp4 --timestamps 2>/dev/null >&2 && no "只有時間" || { [ ! -e z.mp4 ] && ok "有時間沒畫格會失敗、不留殘檔"; }
ffmpeg -v error -y -i "輸入.mp4" -map 0:a -c copy "聲音.mp4"
wine $EXE mux "原始.mp4" "合成.mp4" --audio "聲音.mp4" >/dev/null || no 合成
v() { ffmpeg -v error -i "$1" -map 0:v -c copy -f md5 -; }
[ "$(v "原始.mp4")" = "$(v "合成.mp4")" ] && [ "$(ffmpeg -v error -i "合成.mp4" -map 0:a -c copy -f md5 -)" = "$a" ] && ok "合成：影像、聲音位元組相同" || no 合成
wine $EXE mux "原始.mp4" "無聲.mp4" >/dev/null && [ "$(v "無聲.mp4")" = "$(v "原始.mp4")" ] && ok "沒有聲音也能合成" || no 無聲
wine $EXE encode a b --quality 99 2>/dev/null >&2; [ $? = 2 ] && ok "參數錯誤是 2" || no 參數
X
