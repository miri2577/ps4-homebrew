// Testvideo für HiFlix erzeugen (ohne ffmpeg-Programm, nur mit libav*).
//
//   make_testvideo out.mkv [sekunden] [breite]x[höhe] [h264|hevc|hevc10]
//
// Bild: wandernder Farbverlauf mit Balken und großer Sekundenanzeige, damit
// man Ruckler, Farben und Spulziele erkennt. Ton: zwei Spuren (deutsch 440 Hz,
// englisch 660 Hz, je mit Piepton jede Sekunde). Untertitel: deutsche SRT-Spur
// mit einer Zeile je 5 Sekunden.
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *DIGITS[10] = {
    "111101101101111", "010110010010111", "111001111100111", "111001111001111", "101101111001001",
    "111100111001111", "111100111101111", "111001010010010", "111101111101111", "111101111001111"};

static void digit(uint8_t *y, int stride, int x0, int y0, int s, int d) {
    for (int r = 0; r < 5; r++)
        for (int c = 0; c < 3; c++)
            if (DIGITS[d][r * 3 + c] == '1')
                for (int yy = 0; yy < s; yy++) memset(y + (size_t)(y0 + r * s + yy) * stride + x0 + c * s, 235, s);
}

static void fill_frame(AVFrame *f, int n, double fps, int ten) {
    int w = f->width, h = f->height;
    double t = n / fps;
    for (int yy = 0; yy < h; yy++) {
        for (int xx = 0; xx < w; xx++) {
            int v = 16 + ((xx + (int)(t * 240)) % w) * 219 / w;
            if (ten) ((uint16_t *)(f->data[0] + (size_t)yy * f->linesize[0]))[xx] = (uint16_t)(v << 2);
            else f->data[0][(size_t)yy * f->linesize[0] + xx] = (uint8_t)v;
        }
    }
    for (int yy = 0; yy < h / 2; yy++)
        for (int xx = 0; xx < w / 2; xx++) {
            int u = 128 + (int)(100 * sin(t + xx * 0.01)), v = 128 + (int)(100 * cos(t * 0.7 + yy * 0.01));
            // Farbbalken unten: Rot, Grün, Blau, Weiß
            if (yy > h / 2 * 3 / 4) {
                int bar = xx * 4 / (w / 2);
                static const int bu[4] = {90, 54, 240, 128}, bv[4] = {240, 34, 110, 128};
                u = bu[bar];
                v = bv[bar];
            }
            if (ten) {
                ((uint16_t *)(f->data[1] + (size_t)yy * f->linesize[1]))[xx] = (uint16_t)(u << 2);
                ((uint16_t *)(f->data[2] + (size_t)yy * f->linesize[2]))[xx] = (uint16_t)(v << 2);
            } else {
                f->data[1][(size_t)yy * f->linesize[1] + xx] = (uint8_t)u;
                f->data[2][(size_t)yy * f->linesize[2] + xx] = (uint8_t)v;
            }
        }
    if (!ten) {  // Sekundenanzeige (nur 8 Bit, reicht für Tests)
        int sec = (int)t, s = h / 24;
        char buf[16];
        snprintf(buf, sizeof buf, "%04d", sec);
        for (int i = 0; buf[i]; i++) digit(f->data[0], f->linesize[0], w / 2 - 8 * s + i * 4 * s, h / 3, s, buf[i] - '0');
    }
}

typedef struct {
    AVStream *st;
    AVCodecContext *enc;
} Out;

static void add(AVFormatContext *oc, Out *o, const AVCodec *c) {
    o->st = avformat_new_stream(oc, NULL);
    o->enc = avcodec_alloc_context3(c);
}

static void write_frames(AVFormatContext *oc, Out *o, AVFrame *f) {
    avcodec_send_frame(o->enc, f);
    AVPacket *p = av_packet_alloc();
    while (avcodec_receive_packet(o->enc, p) == 0) {
        av_packet_rescale_ts(p, o->enc->time_base, o->st->time_base);
        p->stream_index = o->st->index;
        av_interleaved_write_frame(oc, p);
    }
    av_packet_free(&p);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "make_testvideo out.mkv [sekunden] [WxH] [h264|hevc|hevc10]\n");
        return 1;
    }
    const char *out = argv[1];
    int secs = argc > 2 ? atoi(argv[2]) : 60;
    int w = 1280, h = 720;
    if (argc > 3) sscanf(argv[3], "%dx%d", &w, &h);
    const char *codec = argc > 4 ? argv[4] : "h264";
    int ten = !strcmp(codec, "hevc10");
    const double fps = 25;

    AVFormatContext *oc;
    avformat_alloc_output_context2(&oc, NULL, NULL, out);
    Out v, a[2], s;
    add(oc, &v, avcodec_find_encoder_by_name(strncmp(codec, "hevc", 4) ? "libx264" : "libx265"));
    v.enc->width = w;
    v.enc->height = h;
    v.enc->time_base = (AVRational){1, (int)fps};
    v.enc->framerate = (AVRational){(int)fps, 1};
    v.enc->pix_fmt = ten ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
    v.enc->gop_size = 50;
    v.enc->colorspace = AVCOL_SPC_BT709;
    v.enc->color_range = AVCOL_RANGE_MPEG;
    av_opt_set(v.enc->priv_data, "preset", "ultrafast", 0);
    if (oc->oformat->flags & AVFMT_GLOBALHEADER) v.enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (avcodec_open2(v.enc, v.enc->codec, NULL) < 0) return 2;
    avcodec_parameters_from_context(v.st->codecpar, v.enc);
    v.st->time_base = v.enc->time_base;

    const char *langs[2] = {"ger", "eng"};
    for (int i = 0; i < 2; i++) {
        add(oc, &a[i], avcodec_find_encoder_by_name("aac"));
        a[i].enc->sample_rate = 48000;
        a[i].enc->sample_fmt = AV_SAMPLE_FMT_FLTP;
        AVChannelLayout l = i == 0 ? (AVChannelLayout)AV_CHANNEL_LAYOUT_5POINT1 : (AVChannelLayout)AV_CHANNEL_LAYOUT_STEREO;
        av_channel_layout_copy(&a[i].enc->ch_layout, &l);
        a[i].enc->bit_rate = 128000;
        a[i].enc->time_base = (AVRational){1, 48000};
        if (oc->oformat->flags & AVFMT_GLOBALHEADER) a[i].enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (avcodec_open2(a[i].enc, a[i].enc->codec, NULL) < 0) return 3;
        avcodec_parameters_from_context(a[i].st->codecpar, a[i].enc);
        a[i].st->time_base = a[i].enc->time_base;
        av_dict_set(&a[i].st->metadata, "language", langs[i], 0);
    }
    add(oc, &s, avcodec_find_encoder_by_name("srt"));
    s.enc->time_base = (AVRational){1, 1000};
    s.enc->subtitle_header = (uint8_t *)av_strdup("");
    if (avcodec_open2(s.enc, s.enc->codec, NULL) < 0) return 4;
    avcodec_parameters_from_context(s.st->codecpar, s.enc);
    s.st->time_base = (AVRational){1, 1000};
    av_dict_set(&s.st->metadata, "language", "ger", 0);

    if (avio_open(&oc->pb, out, AVIO_FLAG_WRITE) < 0) return 5;
    if (avformat_write_header(oc, NULL) < 0) return 6;

    AVFrame *vf = av_frame_alloc();
    vf->width = w;
    vf->height = h;
    vf->format = v.enc->pix_fmt;
    av_frame_get_buffer(vf, 0);
    AVFrame *af = av_frame_alloc();
    int64_t apts = 0;
    int nframes = (int)(secs * fps);
    int next_sub = 0;
    for (int n = 0; n < nframes; n++) {
        av_frame_make_writable(vf);
        fill_frame(vf, n, fps, ten);
        vf->pts = n;
        write_frames(oc, &v, vf);
        double t = (n + 1) / fps;
        // Ton bis zur Bildzeit
        while (apts < t * 48000) {
            for (int i = 0; i < 2; i++) {
                av_frame_unref(af);
                af->nb_samples = a[i].enc->frame_size;
                af->format = AV_SAMPLE_FMT_FLTP;
                av_channel_layout_copy(&af->ch_layout, &a[i].enc->ch_layout);
                af->sample_rate = 48000;
                av_frame_get_buffer(af, 0);
                double freq = i == 0 ? 440 : 660;
                for (int k = 0; k < af->nb_samples; k++) {
                    double ts = (apts + k) / 48000.0;
                    double env = fmod(ts, 1.0) < 0.08 ? 0.5 : 0.08;  // Piepton jede Sekunde
                    float smp = (float)(env * sin(2 * M_PI * freq * ts));
                    for (int c = 0; c < af->ch_layout.nb_channels; c++) ((float *)af->data[c])[k] = smp;
                }
                af->pts = apts;
                write_frames(oc, &a[i], af);
            }
            apts += a[0].enc->frame_size;
        }
        // Untertitel alle 5 Sekunden
        if (t >= next_sub) {
            char text[128], ass[256];
            snprintf(text, sizeof text, "Untertitel bei %d Sekunden", next_sub);
            snprintf(ass, sizeof ass, "%d,0,Default,,0,0,0,,%s", next_sub / 5, text);
            AVSubtitleRect rect = {0};
            AVSubtitleRect *rects[1] = {&rect};
            rect.type = SUBTITLE_ASS;
            rect.ass = ass;
            AVSubtitle sub = {0};
            sub.num_rects = 1;
            sub.rects = rects;
            sub.end_display_time = 3000;
            uint8_t buf[512];
            int len = avcodec_encode_subtitle(s.enc, buf, sizeof buf, &sub);
            if (len > 0) {
                AVPacket *p = av_packet_alloc();
                av_new_packet(p, len);
                memcpy(p->data, buf, len);
                p->pts = p->dts = (int64_t)next_sub * 1000;
                p->duration = 3000;
                p->stream_index = s.st->index;
                av_interleaved_write_frame(oc, p);
                av_packet_free(&p);
            }
            next_sub += 5;
        }
    }
    write_frames(oc, &v, NULL);
    for (int i = 0; i < 2; i++) write_frames(oc, &a[i], NULL);
    av_write_trailer(oc);
    avio_closep(&oc->pb);
    printf("%s: %d s, %dx%d, %s\n", out, secs, w, h, codec);
    return 0;
}
