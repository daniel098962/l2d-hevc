// l2d-hevc：把 MP4 的影像轉成 H.265（HEVC Main、8 位元 4:2:0），聲音原封不動。獨立的命令列程式。
//
//   l2d-hevc probe <寬> <高> <fps>
//   l2d-hevc encode <輸入.mp4> <輸出.mp4> [--encoder auto|nvenc|amf|mf|x265] [--quality 0-51] [--force]
//   l2d-hevc raw <寬> <高> <fps> <輸出.mp4> [同 encode 的選項]：從標準輸入讀 I420 畫格（BT.709、limited range），只有影像
//       --timestamps：每格前面多 8 個位元組（little-endian，微秒），間隔不固定的影片用
//   l2d-hevc mux <影像.mp4> <輸出.mp4> [--audio 聲音.mp4] [--force]：影像和聲音合成一個檔，都不重新編碼
//
// 標準輸出每行一個 JSON，錯誤訊息寫到標準錯誤。結束碼：0 成功、1 失敗、2 參數錯誤。
//
// Copyright (C) 2026 CodePump
// SPDX-License-Identifier: GPL-2.0-or-later
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#ifndef L2D_HEVC_VERSION
#define L2D_HEVC_VERSION "dev"
#endif

typedef struct { const char *id, *codec; enum AVPixelFormat fmt; int hardware; } Encoder;
// 依序試：NVIDIA、AMD、Windows 內建介面（Intel 等其他顯示卡）、libx265（CPU）
static const Encoder ENCODERS[] = {
    {"nvenc", "hevc_nvenc", AV_PIX_FMT_YUV420P, 1},
    {"amf", "hevc_amf", AV_PIX_FMT_NV12, 1},
    {"mf", "hevc_mf", AV_PIX_FMT_NV12, 1},
    {"x265", "libx265", AV_PIX_FMT_YUV420P, 0},
};
#define N_ENCODERS (int)(sizeof(ENCODERS) / sizeof(*ENCODERS))

static int fail(const char *what, int err) {
    char text[AV_ERROR_MAX_STRING_SIZE] = "";
    if (err) av_strerror(err, text, sizeof text);
    fprintf(stderr, "l2d-hevc: %s%s%s\n", what, err ? ": " : "", text);
    return err ? err : AVERROR(EINVAL);
}

static int open_encoder(const Encoder *e, int w, int h, AVRational fps, AVRational tb, int quality,
                        const AVCodecParameters *color, AVCodecContext **out) {
    const AVCodec *codec = avcodec_find_encoder_by_name(e->codec);
    if (!codec) return AVERROR_ENCODER_NOT_FOUND;
    AVCodecContext *c = avcodec_alloc_context3(codec);
    if (!c) return AVERROR(ENOMEM);
    c->width = w;
    c->height = h;
    c->pix_fmt = e->fmt;
    c->time_base = tb;
    c->framerate = fps;
    c->sample_aspect_ratio = (AVRational){1, 1};
    c->gop_size = FFMAX(1, (int)(av_q2d(fps) + 0.5));
    c->max_b_frames = 0;
    c->profile = AV_PROFILE_HEVC_MAIN;
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    c->codec_tag = MKTAG('h', 'v', 'c', '1');
    c->color_range = color && color->color_range ? color->color_range : AVCOL_RANGE_MPEG;
    c->color_primaries = color && color->color_primaries != AVCOL_PRI_UNSPECIFIED ? color->color_primaries : AVCOL_PRI_BT709;
    c->color_trc = color && color->color_trc != AVCOL_TRC_UNSPECIFIED ? color->color_trc : AVCOL_TRC_BT709;
    c->colorspace = color && color->color_space != AVCOL_SPC_UNSPECIFIED ? color->color_space : AVCOL_SPC_BT709;
    AVDictionary *o = NULL;
    if (!strcmp(e->id, "nvenc")) {
        av_dict_set(&o, "preset", "p5", 0);
        av_dict_set(&o, "tune", "hq", 0);
        av_dict_set(&o, "rc", "constqp", 0);
        av_dict_set_int(&o, "qp", quality, 0);
    } else if (!strcmp(e->id, "amf")) {
        av_dict_set(&o, "usage", "transcoding", 0);
        av_dict_set(&o, "quality", "quality", 0);
        av_dict_set(&o, "rc", "cqp", 0);
        av_dict_set_int(&o, "qp_i", quality, 0);
        av_dict_set_int(&o, "qp_p", quality, 0);
    } else if (!strcmp(e->id, "mf")) {
        // Media Foundation 的品質是 0～100，越大越好
        av_dict_set(&o, "hw_encoding", "1", 0);
        av_dict_set(&o, "rate_control", "quality", 0);
        av_dict_set_int(&o, "quality", FFMAX(1, 100 - quality * 100 / 51), 0);
    } else {
        av_dict_set(&o, "preset", (int64_t)w * h > 1920 * 1088 ? "veryfast" : "fast", 0);
        av_dict_set_int(&o, "crf", quality, 0);
        av_dict_set(&o, "x265-params", "log-level=error", 0);
    }
    int r = avcodec_open2(c, codec, &o);
    const AVDictionaryEntry *left = r >= 0 ? av_dict_iterate(o, NULL) : NULL;
    if (left) {
        fprintf(stderr, "l2d-hevc: %s: unknown option %s\n", e->id, left->key);
        r = AVERROR_OPTION_NOT_FOUND;
    }
    av_dict_free(&o);
    if (r < 0) avcodec_free_context(&c);
    *out = c;
    return r;
}

// 開得起來不代表編得出來：真的編幾格灰色，拿到資料才算可用
static int try_encoder(const Encoder *e, int w, int h, AVRational fps) {
    AVCodecContext *c = NULL;
    int r = open_encoder(e, w, h, fps, av_inv_q(fps), 18, NULL, &c), got = 0;
    if (r < 0) return r;
    AVPacket *p = av_packet_alloc();
    for (int i = 0; i < 3 && r >= 0; i++) {
        AVFrame *f = av_frame_alloc();
        f->format = c->pix_fmt;
        f->width = w;
        f->height = h;
        f->pts = i;
        if ((r = av_frame_get_buffer(f, 0)) >= 0) {
            for (int k = 0; k < AV_NUM_DATA_POINTERS && f->buf[k]; k++) memset(f->buf[k]->data, 128, f->buf[k]->size);
            r = avcodec_send_frame(c, f);
        }
        av_frame_free(&f);
        while (r >= 0 && avcodec_receive_packet(c, p) >= 0) { got++; av_packet_unref(p); }
    }
    if (r >= 0) r = avcodec_send_frame(c, NULL);
    while (r >= 0) {
        int q = avcodec_receive_packet(c, p);
        if (q == AVERROR_EOF) break;
        if (q < 0) { r = q; break; }
        got++;
        av_packet_unref(p);
    }
    av_packet_free(&p);
    avcodec_free_context(&c);
    return r < 0 ? r : got == 3 ? 0 : AVERROR_UNKNOWN;
}

static const Encoder *pick(const char *want, int w, int h, AVRational fps) {
    for (int i = 0; i < N_ENCODERS; i++) {
        const Encoder *e = &ENCODERS[i];
        if (strcmp(want, "auto") && strcmp(want, e->id)) continue;
        int r = try_encoder(e, w, h, fps);
        char text[AV_ERROR_MAX_STRING_SIZE] = "";
        if (r < 0) av_strerror(r, text, sizeof text);
        printf("{\"type\":\"probe\",\"encoder\":\"%s\",\"hardware\":%s,\"ok\":%s,\"error\":\"%s\"}\n", e->id, e->hardware ? "true" : "false", r < 0 ? "false" : "true", text);
        fflush(stdout);
        if (r >= 0) return e;
    }
    return NULL;
}

typedef struct {
    AVFormatContext *in, *out;
    AVCodecContext *dec, *enc;
    struct SwsContext *sws;
    AVStream *vin, *vout, *ain, *aout;
    int64_t frames, last_pts;
    double duration;
    int percent;
} Job;

static int drain(Job *j) {
    AVPacket *p = av_packet_alloc();
    if (!p) return AVERROR(ENOMEM);
    int r;
    while ((r = avcodec_receive_packet(j->enc, p)) >= 0) {
        if (!p->duration) p->duration = av_rescale_q(1, av_inv_q(j->enc->framerate), j->enc->time_base);
        av_packet_rescale_ts(p, j->enc->time_base, j->vout->time_base);
        p->stream_index = j->vout->index;
        if ((r = av_interleaved_write_frame(j->out, p)) < 0) break;
    }
    av_packet_free(&p);
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

static int encode_frame(Job *j, AVFrame *f) {
    AVFrame *g = av_frame_alloc();
    if (!g) return AVERROR(ENOMEM);
    g->format = j->enc->pix_fmt;
    g->width = j->enc->width;
    g->height = j->enc->height;
    int r = av_frame_get_buffer(g, 0);
    if (r >= 0 && f->format != g->format) {
        // 只換排列方式（YUV420P 與 NV12），尺寸和色彩範圍不變
        if (!j->sws) j->sws = sws_getContext(f->width, f->height, f->format, g->width, g->height, g->format, SWS_POINT, NULL, NULL, NULL);
        r = j->sws ? sws_scale(j->sws, (const uint8_t *const *)f->data, f->linesize, 0, f->height, g->data, g->linesize) : AVERROR(EINVAL);
    } else if (r >= 0) r = av_frame_copy(g, f);
    if (r >= 0) {
        g->pts = f->best_effort_timestamp;
        // 時間一定要往前走，否則寫檔會失敗
        if (g->pts == AV_NOPTS_VALUE || (j->frames && g->pts <= j->last_pts)) g->pts = j->last_pts + 1;
        j->last_pts = g->pts;
        g->color_range = j->enc->color_range;
        g->color_primaries = j->enc->color_primaries;
        g->color_trc = j->enc->color_trc;
        g->colorspace = j->enc->colorspace;
        r = avcodec_send_frame(j->enc, g);
        if (r >= 0) r = drain(j);
        j->frames++;
        int pct = j->duration > 0 ? (int)(g->pts * av_q2d(j->enc->time_base) / j->duration * 100) : 0;
        pct = av_clip(pct, 0, 99);
        if (pct > j->percent) {
            j->percent = pct;
            printf("{\"type\":\"progress\",\"value\":%.2f}\n", pct / 100.0);
            fflush(stdout);
        }
    }
    av_frame_free(&g);
    return r;
}

static int decode(Job *j, const AVPacket *p) {
    int r = avcodec_send_packet(j->dec, p);
    if (r < 0 && r != AVERROR_EOF) return r;
    AVFrame *f = av_frame_alloc();
    if (!f) return AVERROR(ENOMEM);
    while ((r = avcodec_receive_frame(j->dec, f)) >= 0) {
        r = f->width == j->enc->width && f->height == j->enc->height ? encode_frame(j, f) : AVERROR_INPUT_CHANGED;
        av_frame_unref(f);
        if (r < 0) break;
    }
    av_frame_free(&f);
    return r == AVERROR(EAGAIN) || r == AVERROR_EOF ? 0 : r;
}

static void remove_file(const char *path) {
#ifdef _WIN32
    wchar_t wide[32768];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 32768)) _wremove(wide);
#else
    remove(path);
#endif
}

// 建立輸出檔並寫檔頭（串流要先加好）；沒有 force 時不覆蓋既有的檔案
static int start_output(AVFormatContext *out, const char *output, int force, int *created) {
    int r;
    if (!force) {
        AVIOContext *test = NULL;
        if (avio_open(&test, output, AVIO_FLAG_READ) >= 0) { avio_closep(&test); return AVERROR(EEXIST); }
    }
    if ((r = avio_open(&out->pb, output, AVIO_FLAG_WRITE)) < 0) return r;
    *created = 1;
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "movflags", "+faststart", 0);
    r = avformat_write_header(out, &opts);
    av_dict_free(&opts);
    return r;
}

static void print_done(const Encoder *e, const Job *j) {
    printf("{\"type\":\"done\",\"encoder\":\"%s\",\"hardware\":%s,\"frames\":%lld,\"width\":%d,\"height\":%d}\n", e->id, e->hardware ? "true" : "false", (long long)j->frames, j->enc->width, j->enc->height);
    fflush(stdout);
}

static int transcode(const char *input, const char *output, const char *want, int quality, int force) {
    Job j = {.percent = -1};
    AVPacket *p = NULL;
    const char *step = "open input";
    int r, created = 0;
    if ((r = avformat_open_input(&j.in, input, NULL, NULL)) < 0 || (r = avformat_find_stream_info(j.in, NULL)) < 0) goto end;
    const AVCodec *codec = NULL;
    if ((r = av_find_best_stream(j.in, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0)) < 0) goto end;
    j.vin = j.in->streams[r];
    if ((r = av_find_best_stream(j.in, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0)) >= 0) j.ain = j.in->streams[r];
    step = "decoder";
    if (!(j.dec = avcodec_alloc_context3(codec))) { r = AVERROR(ENOMEM); goto end; }
    if ((r = avcodec_parameters_to_context(j.dec, j.vin->codecpar)) < 0) goto end;
    j.dec->thread_count = 0;
    if ((r = avcodec_open2(j.dec, codec, NULL)) < 0) goto end;
    AVRational fps = av_guess_frame_rate(j.in, j.vin, NULL);
    if (fps.num <= 0 || fps.den <= 0) fps = (AVRational){30, 1};
    // 標準的 FPS 四捨五入成整數（輸入的時間戳換算會有極小誤差）
    int whole = (int)(av_q2d(fps) + 0.5);
    if (whole > 0 && fabs(av_q2d(fps) - whole) < 0.02) fps = (AVRational){whole, 1};
    j.duration = j.in->duration > 0 ? j.in->duration / (double)AV_TIME_BASE : 0;

    step = "no usable H.265 encoder";
    const Encoder *e = pick(want, j.dec->width, j.dec->height, fps);
    if (!e) { r = AVERROR_ENCODER_NOT_FOUND; goto end; }
    if ((r = open_encoder(e, j.dec->width, j.dec->height, fps, j.vin->time_base, quality, j.vin->codecpar, &j.enc)) < 0) goto end;

    step = "open output";
    if ((r = avformat_alloc_output_context2(&j.out, NULL, "mp4", output)) < 0) goto end;
    if (!(j.vout = avformat_new_stream(j.out, NULL)) || (j.ain && !(j.aout = avformat_new_stream(j.out, NULL)))) { r = AVERROR(ENOMEM); goto end; }
    if ((r = avcodec_parameters_from_context(j.vout->codecpar, j.enc)) < 0) goto end;
    j.vout->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
    j.vout->time_base = j.vin->time_base;
    j.vout->avg_frame_rate = fps;
    if (j.ain) {
        if ((r = avcodec_parameters_copy(j.aout->codecpar, j.ain->codecpar)) < 0) goto end;
        j.aout->codecpar->codec_tag = 0;
        j.aout->time_base = j.ain->time_base;
    }
    if ((r = start_output(j.out, output, force, &created)) < 0) goto end;

    step = "encode";
    if (!(p = av_packet_alloc())) { r = AVERROR(ENOMEM); goto end; }
    while ((r = av_read_frame(j.in, p)) >= 0) {
        if (p->stream_index == j.vin->index) r = decode(&j, p);
        else if (j.ain && p->stream_index == j.ain->index) {
            av_packet_rescale_ts(p, j.ain->time_base, j.aout->time_base);
            p->stream_index = j.aout->index;
            p->pos = -1;
            r = av_interleaved_write_frame(j.out, p);
        }
        av_packet_unref(p);
        if (r < 0) goto end;
    }
    if (r != AVERROR_EOF) goto end;
    if ((r = decode(&j, NULL)) < 0 || (r = avcodec_send_frame(j.enc, NULL)) < 0 || (r = drain(&j)) < 0) goto end;
    if (!j.frames) { r = AVERROR_INVALIDDATA; goto end; }
    step = "finish output";
    if ((r = av_write_trailer(j.out)) < 0) goto end;
    if ((r = avio_closep(&j.out->pb)) < 0) goto end;
    print_done(e, &j);
    r = 0;
end:
    if (r < 0) fail(step, r);
    av_packet_free(&p);
    sws_freeContext(j.sws);
    avcodec_free_context(&j.dec);
    avcodec_free_context(&j.enc);
    avformat_close_input(&j.in);
    if (j.out) {
        if (j.out->pb) avio_closep(&j.out->pb);
        avformat_free_context(j.out);
    }
    if (r < 0 && created) remove_file(output);
    return r < 0 ? 1 : 0;
}

// 讀滿一格：1＝讀到、0＝剛好結束、負的＝中途斷掉
static int read_frame(uint8_t *to, size_t size) {
    size_t n = fread(to, 1, size, stdin);
    if (n == size) return 1;
    return !n && !ferror(stdin) ? 0 : AVERROR_INVALIDDATA;
}

// 標準輸入的 I420 畫格 → H.265。先選好編碼器才開始讀，所以選編碼器的結果（probe）會先印出來
static int encode_raw(int w, int h, int fps, const char *output, const char *want, int quality, int force, int timed) {
    Job j = {.percent = -1};
    const char *step = "no usable H.265 encoder";
    int r, created = 0;
    AVFrame *f = NULL;
    uint8_t *data = NULL;
    AVRational rate = {fps, 1};
    const Encoder *e = pick(want, w, h, rate);
    if (!e) { r = AVERROR_ENCODER_NOT_FOUND; goto end; }
    if ((r = open_encoder(e, w, h, rate, timed ? (AVRational){1, 1000000} : av_inv_q(rate), quality, NULL, &j.enc)) < 0) goto end;
    step = "open output";
    if ((r = avformat_alloc_output_context2(&j.out, NULL, "mp4", output)) < 0) goto end;
    if (!(j.vout = avformat_new_stream(j.out, NULL))) { r = AVERROR(ENOMEM); goto end; }
    if ((r = avcodec_parameters_from_context(j.vout->codecpar, j.enc)) < 0) goto end;
    j.vout->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
    j.vout->time_base = j.enc->time_base;
    j.vout->avg_frame_rate = rate;
    if ((r = start_output(j.out, output, force, &created)) < 0) goto end;
    step = "encode";
    size_t size = (size_t)w * h * 3 / 2;
    if (!(data = av_malloc(size)) || !(f = av_frame_alloc())) { r = AVERROR(ENOMEM); goto end; }
    f->format = AV_PIX_FMT_YUV420P;
    f->width = w;
    f->height = h;
    if ((r = av_image_fill_arrays(f->data, f->linesize, data, AV_PIX_FMT_YUV420P, w, h, 1)) < 0) goto end;
    for (;;) {
        uint8_t at[8];
        f->best_effort_timestamp = j.frames;
        if (timed) {
            if ((r = read_frame(at, sizeof at)) <= 0) break;
            f->best_effort_timestamp = (int64_t)AV_RL64(at);
        }
        if ((r = read_frame(data, size)) <= 0) {
            // 有時間卻沒有畫格＝中途斷掉
            if (!r && timed) r = AVERROR_INVALIDDATA;
            break;
        }
        if ((r = encode_frame(&j, f)) < 0) goto end;
    }
    if (r < 0) { step = "input ended in the middle of a frame"; goto end; }
    if ((r = avcodec_send_frame(j.enc, NULL)) < 0 || (r = drain(&j)) < 0) goto end;
    if (!j.frames) { r = AVERROR_INVALIDDATA; goto end; }
    step = "finish output";
    if ((r = av_write_trailer(j.out)) < 0) goto end;
    if ((r = avio_closep(&j.out->pb)) < 0) goto end;
    print_done(e, &j);
    r = 0;
end:
    if (r < 0) fail(step, r);
    // data 是自己的記憶體，畫格只是指過去
    av_frame_free(&f);
    av_free(data);
    sws_freeContext(j.sws);
    avcodec_free_context(&j.enc);
    if (j.out) {
        if (j.out->pb) avio_closep(&j.out->pb);
        avformat_free_context(j.out);
    }
    if (r < 0 && created) remove_file(output);
    return r < 0 ? 1 : 0;
}

// 影像與聲音合成一個檔（原封不動複製）
static int mux(const char *video, const char *audio, const char *output, int force) {
    AVFormatContext *in[2] = {NULL, NULL}, *out = NULL;
    AVStream *from[2] = {NULL, NULL}, *to[2] = {NULL, NULL};
    AVPacket *p[2] = {NULL, NULL};
    const char *step = "open input";
    int r = 0, created = 0, n = audio ? 2 : 1, more[2] = {0, 0};
    if ((r = avformat_alloc_output_context2(&out, NULL, "mp4", output)) < 0) goto end;
    for (int i = 0; i < n; i++) {
        if ((r = avformat_open_input(&in[i], i ? audio : video, NULL, NULL)) < 0 || (r = avformat_find_stream_info(in[i], NULL)) < 0) goto end;
        if ((r = av_find_best_stream(in[i], i ? AVMEDIA_TYPE_AUDIO : AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0)) < 0) goto end;
        from[i] = in[i]->streams[r];
        if (!(to[i] = avformat_new_stream(out, NULL)) || !(p[i] = av_packet_alloc())) { r = AVERROR(ENOMEM); goto end; }
        if ((r = avcodec_parameters_copy(to[i]->codecpar, from[i]->codecpar)) < 0) goto end;
        if (i) to[i]->codecpar->codec_tag = 0;
        to[i]->time_base = from[i]->time_base;
        to[i]->avg_frame_rate = from[i]->avg_frame_rate;
        more[i] = 1;
    }
    step = "open output";
    if ((r = start_output(out, output, force, &created)) < 0) goto end;
    step = "copy";
    // 兩邊輪流讀時間比較早的，不用把整段放在記憶體
    double at[2] = {0, 0};
    while (more[0] || more[1]) {
        int i = !more[0] || (more[1] && at[1] < at[0]);
        r = av_read_frame(in[i], p[i]);
        if (r == AVERROR_EOF) { more[i] = 0; continue; }
        if (r < 0) goto end;
        if (p[i]->stream_index == from[i]->index) {
            if (p[i]->dts != AV_NOPTS_VALUE) at[i] = p[i]->dts * av_q2d(from[i]->time_base);
            av_packet_rescale_ts(p[i], from[i]->time_base, to[i]->time_base);
            p[i]->stream_index = to[i]->index;
            p[i]->pos = -1;
            if ((r = av_interleaved_write_frame(out, p[i])) < 0) goto end;
        }
        av_packet_unref(p[i]);
    }
    step = "finish output";
    if ((r = av_write_trailer(out)) < 0 || (r = avio_closep(&out->pb)) < 0) goto end;
    printf("{\"type\":\"done\",\"encoder\":\"copy\",\"hardware\":false}\n");
    fflush(stdout);
    r = 0;
end:
    if (r < 0) fail(step, r);
    for (int i = 0; i < 2; i++) {
        av_packet_free(&p[i]);
        avformat_close_input(&in[i]);
    }
    if (out) {
        if (out->pb) avio_closep(&out->pb);
        avformat_free_context(out);
    }
    if (r < 0 && created) remove_file(output);
    return r < 0 ? 1 : 0;
}

static int usage(void) {
    fputs("l2d-hevc " L2D_HEVC_VERSION "\n"
          "  l2d-hevc probe <width> <height> <fps>\n"
          "  l2d-hevc encode <in.mp4> <out.mp4> [--encoder auto|nvenc|amf|mf|x265] [--quality 0-51] [--force]\n"
          "  l2d-hevc raw <width> <height> <fps> <out.mp4> [same options as encode] [--timestamps]   (I420 frames on stdin)\n"
          "  l2d-hevc mux <video.mp4> <out.mp4> [--audio audio.mp4] [--force]\n"
          "  l2d-hevc version\n"
          "GPL-2.0-or-later. Contains FFmpeg and x265.\n", stderr);
    return 2;
}

static int number(const char *s, int lo, int hi, int *out) {
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end || v < lo || v > hi) return 0;
    *out = (int)v;
    return 1;
}

static int run(int argc, char **argv) {
    av_log_set_level(AV_LOG_ERROR);
    if (argc == 2 && !strcmp(argv[1], "version")) {
        printf("{\"type\":\"version\",\"version\":\"%s\",\"ffmpeg\":\"%s\",\"license\":\"%s\"}\n", L2D_HEVC_VERSION, av_version_info(), avcodec_license());
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "probe")) {
        int w, h, fps;
        if (!number(argv[2], 16, 16384, &w) || !number(argv[3], 16, 16384, &h) || !number(argv[4], 1, 480, &fps) || w % 2 || h % 2) return usage();
        return pick("auto", w, h, (AVRational){fps, 1}) ? 0 : 1;
    }
    int raw = argc >= 6 && !strcmp(argv[1], "raw");
    if (raw || (argc >= 4 && !strcmp(argv[1], "encode"))) {
        const char *want = "auto";
        int quality = 16, force = 0, timed = 0, w = 0, h = 0, fps = 0;
        if (raw && (!number(argv[2], 16, 16384, &w) || !number(argv[3], 16, 16384, &h) || !number(argv[4], 1, 480, &fps) || w % 2 || h % 2)) return usage();
        for (int i = raw ? 6 : 4; i < argc; i++) {
            if (!strcmp(argv[i], "--force")) force = 1;
            else if (raw && !strcmp(argv[i], "--timestamps")) timed = 1;
            else if (!strcmp(argv[i], "--encoder") && i + 1 < argc) want = argv[++i];
            else if (!strcmp(argv[i], "--quality") && i + 1 < argc) { if (!number(argv[++i], 0, 51, &quality)) return usage(); }
            else return usage();
        }
        int known = !strcmp(want, "auto");
        for (int i = 0; i < N_ENCODERS; i++) known |= !strcmp(want, ENCODERS[i].id);
        if (!known) return usage();
        return raw ? encode_raw(w, h, fps, argv[5], want, quality, force, timed) : transcode(argv[2], argv[3], want, quality, force);
    }
    if (argc >= 4 && !strcmp(argv[1], "mux")) {
        const char *audio = NULL;
        int force = 0;
        for (int i = 4; i < argc; i++) {
            if (!strcmp(argv[i], "--force")) force = 1;
            else if (!strcmp(argv[i], "--audio") && i + 1 < argc) audio = argv[++i];
            else return usage();
        }
        return mux(argv[2], audio, argv[3], force);
    }
    return usage();
}

#ifdef _WIN32
// Windows 的參數是 UTF-16，FFmpeg 的檔名要 UTF-8
int wmain(int argc, wchar_t **wide) {
    char **argv = calloc(argc + 1, sizeof *argv);
    if (!argv) return 1;
    for (int i = 0; i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL, NULL);
        if (n <= 0 || !(argv[i] = malloc(n))) return 1;
        WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, argv[i], n, NULL, NULL);
    }
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
    return run(argc, argv);
}
#else
int main(int argc, char **argv) { return run(argc, argv); }
#endif
