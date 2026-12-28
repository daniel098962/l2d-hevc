# l2d-hevc

把 MP4（H.264）的影像轉成 H.265（HEVC Main、8 位元 4:2:0），聲音原封不動複製。獨立的 Windows x64 命令列程式，不用安裝。

A small standalone command-line tool that converts the video track of an MP4 (H.264) to H.265 and copies the audio untouched. Windows x64, no installation.

## 用法 Usage

```
l2d-hevc probe <寬> <高> <fps>
l2d-hevc encode <輸入.mp4> <輸出.mp4> [--encoder auto|nvenc|amf|mf|x265] [--quality 0-51] [--force]
l2d-hevc version
```

- `auto` 依序試 NVIDIA（NVENC）、AMD（AMF）、Windows Media Foundation（Intel 等）、libx265（CPU），用第一個真的編得出來的。
- `--quality` 越小越清楚、檔案越大，預設 16。
- 沒有 `--force` 時不覆蓋既有的檔案。
- 標準輸出每行一個 JSON（`probe`、`progress`、`done`），錯誤訊息在標準錯誤。結束碼：0 成功、1 失敗、2 參數錯誤。

## 自己編譯 Build

只需要 Docker：

```
./build.sh      # 產出 dist/l2d-hevc.exe
```

用到的上游版本與提交編號在 [`versions.env`](versions.env)，編譯選項在 [`build-inside.sh`](build-inside.sh)；都沒有修改過上游的原始碼。
每個發行版本都附上 `l2d-hevc-<版本>-source.tar.xz`，裡面是編出那個執行檔的完整原始碼。

## 授權 License

本程式以 **GPL-2.0-or-later** 授權，全文見 [`LICENSE`](LICENSE)。沒有任何擔保。

| 元件 | 授權 |
|---|---|
| [FFmpeg](https://ffmpeg.org/)（`--enable-gpl`） | GPL-2.0-or-later |
| [x265](https://www.x265.org/) | GPL-2.0-or-later |
| [nv-codec-headers](https://github.com/FFmpeg/nv-codec-headers) | MIT |
| [AMF](https://github.com/GPUOpen-LibrariesAndSDKs/AMF) 標頭檔 | MIT |
| mingw-w64 執行階段、libgcc、libstdc++ | 寬鬆授權／GPL 附執行階段例外 |

H.265／HEVC 可能受專利保護，GPL 不包含專利授權。
