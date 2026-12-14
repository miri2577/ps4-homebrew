#include "player.h"

#include "hwdec.h"
#include "stream.h"
#include "yuv.h"

#include "jobs.h"
#include "pk.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <unistd.h>

namespace {

constexpr int RING = 8;                          // fertige RGBA-Bilder
constexpr size_t MAX_QUEUE = 24u * 1024 * 1024;  // Paketpuffer gesamt

struct Pkt {
    AVPacket *p = nullptr;  // nullptr = Marke (flush oder eof)
    int serial = 0;
    bool eof = false;
};

class PacketQueue {
public:
    void push(Pkt k) {
        jobs::Lock l(m_);
        if (k.p) bytes_ += k.p->size;
        q_.push_back(k);
        c_.signal();
    }
    // false = abgebrochen. Wartet höchstens ~20 ms je Aufruf.
    bool pop(Pkt &out, const std::atomic<bool> &abort) {
        jobs::Lock l(m_);
        if (q_.empty()) {
            m_.unlock();
            usleep(4000);
            m_.lock();
            if (q_.empty()) return false;
        }
        (void)abort;
        out = q_.front();
        q_.pop_front();
        if (out.p) bytes_ -= out.p->size;
        return true;
    }
    void clear() {
        jobs::Lock l(m_);
        for (auto &k : q_)
            if (k.p) av_packet_free(&k.p);
        q_.clear();
        bytes_ = 0;
    }
    size_t bytes() {
        jobs::Lock l(m_);
        return bytes_;
    }
    size_t count() {
        jobs::Lock l(m_);
        return q_.size();
    }

private:
    jobs::Mutex m_;
    jobs::Cond c_;
    std::deque<Pkt> q_;
    size_t bytes_ = 0;
};

struct Frame {
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    int tw = 0;  // Zeilenbreite im Puffer: auf 32 Pixel aufgefüllt
    double pts = 0;
    int serial = 0;
    bool ready = false;
};

// Piglet lädt Texturen, deren Breite kein Vielfaches von 32 ist, extrem langsam
// hoch (Slim: 1712 breit 40 ms je Bild). Jellyfin-PS4: 1436 -> 50 ms, 1440 -> 1,7 ms.
inline int padded_width(int w) { return (w + 31) & ~31; }

struct Cue {
    double start, end;
    std::string text;
};

std::string lang_label(AVStream *st, const char *kind) {
    std::string out;
    AVDictionaryEntry *lang = av_dict_get(st->metadata, "language", nullptr, 0);
    AVDictionaryEntry *title = av_dict_get(st->metadata, "title", nullptr, 0);
    std::string l = lang ? lang->value : "";
    if (l == "ger" || l == "deu" || l == "de") out = "Deutsch";
    else if (l == "eng" || l == "en") out = "Englisch";
    else if (l == "fre" || l == "fra") out = "Französisch";
    else if (l == "spa") out = "Spanisch";
    else if (l == "ita") out = "Italienisch";
    else if (l == "jpn") out = "Japanisch";
    else if (!l.empty() && l != "und") out = l;
    else out = kind;
    const char *codec = avcodec_get_name(st->codecpar->codec_id);
    if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
        std::string c = codec;
        std::transform(c.begin(), c.end(), c.begin(), ::toupper);
        if (c == "DTS" || c == "DCA") c = "DTS";
        out += "  (" + c;
        int ch = st->codecpar->ch_layout.nb_channels;
        if (ch == 6) out += " 5.1";
        else if (ch == 8) out += " 7.1";
        else if (ch == 2) out += " Stereo";
        out += ")";
    }
    if (title && *title->value) out += " - " + std::string(title->value);
    if (st->disposition & AV_DISPOSITION_FORCED) out += " [erzwungen]";
    return out;
}

bool is_german(AVStream *st) {
    AVDictionaryEntry *lang = av_dict_get(st->metadata, "language", nullptr, 0);
    if (!lang) return false;
    std::string l = lang->value;
    return l == "ger" || l == "deu" || l == "de";
}

// ASS-Zeile -> reiner Text ("Dialogue: 0,0:00:01.00,...,Text" oder ffmpeg-Format "0,0,Default,,0,0,0,,Text")
std::string ass_text(const char *ass) {
    std::string s = ass;
    int commas = s.rfind("Dialogue:", 0) == 0 ? 9 : 8;
    size_t p = 0;
    for (int i = 0; i < commas && p != std::string::npos; i++) p = s.find(',', p + (i ? 1 : 0));
    std::string t = p == std::string::npos ? s : s.substr(p + 1);
    std::string out;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] == '{') {  // Formatierung überspringen
            size_t e = t.find('}', i);
            if (e == std::string::npos) break;
            i = e;
        } else if (t[i] == '\\' && i + 1 < t.size() && (t[i + 1] == 'N' || t[i + 1] == 'n')) {
            out += '\n';
            i++;
        } else if (t[i] == '\\' && i + 1 < t.size() && t[i + 1] == 'h') {
            out += ' ';
            i++;
        } else out += t[i];
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) out.pop_back();
    return out;
}

double srt_time(const std::string &s) {
    int h = 0, m = 0, sec = 0, ms = 0;
    if (sscanf(s.c_str(), "%d:%d:%d%*[,.]%d", &h, &m, &sec, &ms) < 3) return -1;
    return h * 3600 + m * 60 + sec + ms / 1000.0;
}

std::vector<Cue> parse_srt(const std::string &srt) {
    std::vector<Cue> out;
    size_t p = 0;
    std::string text = srt;
    if (text.rfind("\xEF\xBB\xBF", 0) == 0) text = text.substr(3);
    while (p < text.size()) {
        size_t arrow = text.find("-->", p);
        if (arrow == std::string::npos) break;
        size_t ls = text.rfind('\n', arrow);
        ls = ls == std::string::npos ? 0 : ls + 1;
        size_t le = text.find('\n', arrow);
        if (le == std::string::npos) break;
        double a = srt_time(text.substr(ls, arrow - ls)), b = srt_time(text.substr(arrow + 3, le - arrow - 3));
        size_t end = text.find("\n\n", le + 1), end2 = text.find("\r\n\r\n", le + 1);
        if (end2 != std::string::npos && (end == std::string::npos || end2 < end)) end = end2;
        if (end == std::string::npos) end = text.size();
        std::string body = text.substr(le + 1, end - le - 1), clean;
        bool tagm = false;
        for (char c : body) {
            if (c == '\r') continue;
            if (c == '<') tagm = true;
            else if (c == '>') tagm = false;
            else if (!tagm) clean += c;
        }
        while (!clean.empty() && clean.back() == '\n') clean.pop_back();
        if (a >= 0 && b > a) out.push_back(Cue{a, b, clean});
        p = end + 2;
    }
    return out;
}

}  // namespace

struct Player::Impl {
    Player *owner;
    std::string url;
    std::vector<std::string> headers;
    double start = 0;

    std::atomic<bool> abort{false};
    std::atomic<int> threads{0};
    std::atomic<int> state{IDLE};
    mutable jobs::Mutex m;  // schützt error, Spuren, Ring, Uhr, Cues
    std::string error;

    std::unique_ptr<HttpStream> stream;
    AVFormatContext *fmt = nullptr;
    AVIOContext *avio = nullptr;
    AVCodecContext *vdec = nullptr, *adec = nullptr, *sdec = nullptr;
    // Hardware-Dekoder (PS4): Pakete laufen durch mp4toannexb, vor dem ersten
    // Paket nach Start/Sprung kommen die Parametersätze (SPS/PPS/VPS).
    std::unique_ptr<hwdec::Decoder> hw;
    AVBSFContext *bsf = nullptr;
    std::vector<uint8_t> hw_ps, hw_au;
    bool hw_need_ps = true, hw_seen_picture = false;
    int hw_errors = 0;
    std::atomic<bool> hw_active{false};
    int vstream = -1, astream = -1, sstream = -1;
    std::atomic<int> want_astream{-1}, want_sstream{-1};
    std::vector<Track> atracks, stracks;
    double duration = 0;
    AVRational vtb{1, 1000}, atb{1, 1000};
    float sar_aspect = 16.0f / 9.0f;

    PacketQueue vq, aq, sq;
    std::atomic<int> serial{0};
    std::atomic<bool> seek_req{false};
    std::atomic<double> seek_to{0};
    std::atomic<double> discard_before{-1};  // nach Spulen: Bilder davor verwerfen
    std::atomic<bool> demux_eof{false}, vdone{false}, adone{false};

    Frame ring[RING];
    int ring_read = 0, ring_write = 0;

    // Uhr
    bool have_audio = false;
    double clock_pts = 0, clock_time = 0;  // Ton: pts an Zeitpunkt clock_time
    double paused_pos = -1;
    double last_shown = 0;
    int shown_serial = -1;

    std::vector<Cue> cues, external;
    std::atomic<bool> use_external{false};

    // Statistik
    std::atomic<int> shown{0}, dropped{0}, late_decode{0};
    std::atomic<double> convert_ms{0};

    void fail(const std::string &e) {
        jobs::Lock l(m);
        if (error.empty()) error = e;
        state = FAILED;
        pk::log("player: %s", e.c_str());
    }

    double clock() const {
        jobs::Lock l(m);
        if (paused_pos >= 0) return paused_pos;
        double t = pk::now();
        double ext = std::min(t - clock_time, have_audio ? 0.5 : 1e9);
        return clock_pts + ext;
    }

    void set_clock(double pts) {
        jobs::Lock l(m);
        clock_pts = pts;
        clock_time = pk::now();
        if (paused_pos >= 0) paused_pos = pts;
    }

    static int io_read(void *op, uint8_t *buf, int n) {
        auto *s = (HttpStream *)op;
        int r = s->read(buf, n);
        if (r == 0) return AVERROR_EOF;
        return r < 0 ? AVERROR(EIO) : r;
    }
    static int64_t io_seek(void *op, int64_t off, int whence) { return ((HttpStream *)op)->seek(off, whence); }
    static int interrupt(void *op) { return ((Impl *)op)->abort ? 1 : 0; }

    bool open_codec(int idx, AVCodecContext *&ctx, bool video) {
        if (idx < 0) return false;
        AVStream *st = fmt->streams[idx];
        const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!codec) {
            pk::log("player: kein Dekoder für %s", avcodec_get_name(st->codecpar->codec_id));
            return false;
        }
        ctx = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(ctx, st->codecpar);
        ctx->pkt_timebase = st->time_base;
        if (video) {
#if defined(PK_PS4)
            ctx->thread_count = 6;  // Jaguar: 6 Kerne für Spiele/Apps nutzbar
#else
            ctx->thread_count = 0;
#endif
            ctx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        }
        if (avcodec_open2(ctx, codec, nullptr) < 0) {
            avcodec_free_context(&ctx);
            return false;
        }
        return true;
    }

    // --- Demux ------------------------------------------------------------------------
    void demux() {
        AVPacket *pkt = av_packet_alloc();
        while (!abort) {
            if (seek_req) {
                double t = seek_to;
                int64_t ts = (int64_t)(t * AV_TIME_BASE);
                int r = avformat_seek_file(fmt, -1, INT64_MIN, ts, ts, AVSEEK_FLAG_BACKWARD);
                if (r < 0) r = av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
                if (r < 0) pk::log("player: Spulen auf %.1f fehlgeschlagen", t);
                else pk::log("player: Sprung auf %.1f s", t);
                int s = ++serial;
                vq.clear();
                aq.clear();
                sq.clear();
                // Spurwechsel mitnehmen
                astream = want_astream;
                sstream = want_sstream;
                vq.push(Pkt{nullptr, s, false});
                aq.push(Pkt{nullptr, s, false});
                sq.push(Pkt{nullptr, s, false});
                discard_before = t;
                demux_eof = false;
                vdone = adone = false;
                set_clock(t);
                {
                    jobs::Lock l(m);
                    cues.clear();
                }
                seek_req = false;
            }
            if (demux_eof || vq.bytes() + aq.bytes() > MAX_QUEUE || (vq.count() > 600 && aq.count() > 600)) {
                usleep(10000);
                continue;
            }
            int r = av_read_frame(fmt, pkt);
            if (r < 0) {
                if (abort) break;
                if (r == AVERROR_EOF || avio_feof(fmt->pb)) {
                    demux_eof = true;
                    vq.push(Pkt{nullptr, serial, true});
                    aq.push(Pkt{nullptr, serial, true});
                    continue;
                }
                pk::log("player: Lesefehler %d", r);
                usleep(200000);
                continue;
            }
            AVPacket *copy = av_packet_alloc();
            av_packet_move_ref(copy, pkt);
            if (copy->stream_index == vstream) vq.push(Pkt{copy, serial});
            else if (copy->stream_index == astream) aq.push(Pkt{copy, serial});
            else if (copy->stream_index == sstream && sstream >= 0) sq.push(Pkt{copy, serial});
            else av_packet_free(&copy);
        }
        av_packet_free(&pkt);
    }

    // --- Video --------------------------------------------------------------------------

    // --- Hardware-Dekoder ------------------------------------------------------------

    void open_hw() {
        AVStream *st = fmt->streams[vstream];
        if (file_exists(pk::data_path("software-video"))) {
            pk::log("player: Hardware-Dekoder abgeschaltet (Datei software-video)");
            return;
        }
        std::string why;
        hw = hwdec::Decoder::create(st->codecpar, why);
        if (!hw) {
            pk::log("player: Software-Dekoder (%s)", why.c_str());
            return;
        }
        const char *name = st->codecpar->codec_id == AV_CODEC_ID_H264 ? "h264_mp4toannexb" : "hevc_mp4toannexb";
        const AVBitStreamFilter *f = av_bsf_get_by_name(name);
        if (!f || av_bsf_alloc(f, &bsf) < 0) {
            pk::log("player: %s fehlt - Software-Dekoder", name);
            hw.reset();
            return;
        }
        avcodec_parameters_copy(bsf->par_in, st->codecpar);
        bsf->time_base_in = st->time_base;
        if (av_bsf_init(bsf) < 0) {
            pk::log("player: %s lässt sich nicht starten - Software-Dekoder", name);
            av_bsf_free(&bsf);
            hw.reset();
            return;
        }
        // Nach der Umwandlung stehen die Parametersätze in Annex-B-Form in par_out
        const AVCodecParameters *po = bsf->par_out;
        if (po->extradata_size > 4 && po->extradata[0] == 0 && po->extradata[1] == 0)
            hw_ps.assign(po->extradata, po->extradata + po->extradata_size);
        hw_active = true;
        pk::log("player: Hardware-Dekoder %s", hw->name());
    }

    static bool file_exists(const std::string &p) {
        FILE *f = fopen(p.c_str(), "rb");
        if (f) fclose(f);
        return f != nullptr;
    }

    // Zu viele Fehler: auf Software umschalten und an der aktuellen Stelle weiter
    void hw_give_up(const char *why) {
        pk::log("player: Hardware-Dekoder aufgegeben (%s) - weiter in Software", why);
        hw.reset();
        av_bsf_free(&bsf);
        hw_active = false;
        if (vdec) {
            seek_to = std::max(0.0, last_shown > 0 ? (double)last_shown : (double)discard_before);
            seek_req = true;  // ab dem letzten Schlüsselbild neu, jetzt in Software
        } else {
            fail("Video lässt sich nicht dekodieren");
        }
    }

    // Ein Paket in den Hardware-Dekoder. false = Sprung oder Abbruch.
    bool hw_feed(AVPacket *pkt, int cur_serial, bool &delivered, SwsContext *&sws) {
        bool keep_going = true;
        auto out = [&](const hwdec::Picture &pic) {
            if (!keep_going) return;
            hw_seen_picture = true;
            double pts = pic.pts == AV_NOPTS_VALUE ? 0 : pic.pts * av_q2d(vtb);
            if (fmt->start_time != AV_NOPTS_VALUE) pts -= fmt->start_time / (double)AV_TIME_BASE;
            if (pts < discard_before - 0.04) return;  // nur bis zum Sprungziel dekodiert
            if (!deliver_picture(pic, pts, cur_serial)) keep_going = false;
            else delivered = true;
        };
        if (!pkt) {  // Ende
            hw->drain(out);
            return keep_going;
        }
        if (av_bsf_send_packet(bsf, pkt) < 0) return true;
        AVPacket *o = av_packet_alloc();
        while (keep_going && av_bsf_receive_packet(bsf, o) == 0) {
            const uint8_t *data = o->data;
            size_t n = (size_t)o->size;
            if (hw_need_ps && !hw_ps.empty()) {  // Parametersätze voranstellen
                hw_au.assign(hw_ps.begin(), hw_ps.end());
                hw_au.insert(hw_au.end(), o->data, o->data + o->size);
                data = hw_au.data();
                n = hw_au.size();
            }
            hw_need_ps = false;
            int64_t ts = o->pts != AV_NOPTS_VALUE ? o->pts : o->dts;
            double d0 = pk::now();
            bool ok = hw->decode(data, n, ts, out);
            prod_note_decode(pk::now() - d0);
            if (!ok) {
                hw_errors++;
                if ((!hw_seen_picture && hw_errors >= 8) || hw_errors >= 200) {
                    av_packet_free(&o);
                    hw_give_up("Dekoderfehler");
                    return false;
                }
            }
            av_packet_unref(o);
        }
        av_packet_free(&o);
        (void)sws;
        return keep_going;
    }

    // Ein Bild vom Hardware-Dekoder umrechnen und in den Ring legen.
    // Messwerte des Erzeugers (Videothread), alle 5 s ins Protokoll
    double prod_log = 0, prod_dec_sum = 0, prod_dec_max = 0, prod_lead_min = 1e9, prod_lead_sum = 0, prod_wait = 0;
    int prod_dec_n = 0, prod_pics = 0;
    void prod_note_decode(double dt) {
        prod_dec_sum += dt;
        prod_dec_max = std::max(prod_dec_max, dt);
        prod_dec_n++;
        double t = pk::now();
        if (prod_log == 0) prod_log = t;
        if (t - prod_log >= 5) {
            pk::log("Erzeuger: %d Pakete, Dekodieren %.1f ms (max %.1f), %d Bilder, Vorlauf %.0f ms (min %.0f), Warten auf Ring %.0f ms",
                    prod_dec_n, prod_dec_n ? prod_dec_sum / prod_dec_n * 1000 : 0, prod_dec_max * 1000, prod_pics,
                    prod_pics ? prod_lead_sum / prod_pics * 1000 : 0, prod_pics ? prod_lead_min * 1000 : 0,
                    prod_wait * 1000);
            prod_log = t;
            prod_dec_sum = prod_dec_max = prod_lead_sum = prod_wait = 0;
            prod_lead_min = 1e9;
            prod_dec_n = prod_pics = 0;
        }
    }

    bool deliver_picture(const hwdec::Picture &pic, double pts, int cur_serial) {
        AVStream *st = fmt->streams[vstream];
        const bool bt709 = st->codecpar->color_space == AVCOL_SPC_BT709 ||
                           (st->codecpar->color_space == AVCOL_SPC_UNSPECIFIED && pic.h >= 720);
        const bool full = st->codecpar->color_range == AVCOL_RANGE_JPEG;
        return deliver_with(pic.w, pic.h, pts, cur_serial, st->codecpar->sample_aspect_ratio, [&](uint8_t *rgba) {
            yuv::Coef c = yuv::coef(bt709, full);
            const int stride = padded_width(pic.w) * 4;
            if (pic.bits > 8) yuv::convert_sp<uint16_t>(pic.y, pic.uv, pic.pitch, rgba, stride, pic.w, pic.h, c);
            else yuv::convert_sp<uint8_t>(pic.y, pic.uv, pic.pitch, rgba, stride, pic.w, pic.h, c);
        });
    }

    // Platz im Ring abwarten, convert(rgba) füllen lassen, Bild freigeben.
    template <typename Fn>
    bool deliver_with(int w, int h, double pts, int cur_serial, AVRational sar, Fn convert) {
        Frame *slot = nullptr;
        double w0 = pk::now();
        while (!abort && serial == cur_serial) {
            {
                jobs::Lock l(m);
                if (!ring[ring_write].ready) {
                    slot = &ring[ring_write];
                    break;
                }
            }
            usleep(3000);
        }
        if (!slot || serial != cur_serial) return false;
        double t0 = pk::now();
        prod_wait += t0 - w0;
        double lead = pts - clock();
        prod_lead_sum += lead;
        prod_lead_min = std::min(prod_lead_min, lead);
        prod_pics++;
        slot->rgba.resize((size_t)padded_width(w) * h * 4);
        convert(slot->rgba.data());
        convert_ms = convert_ms * 0.9 + (pk::now() - t0) * 1000 * 0.1;
        jobs::Lock l(m);
        slot->w = w;
        slot->tw = padded_width(w);
        slot->h = h;
        slot->pts = pts;
        slot->serial = cur_serial;
        slot->ready = true;
        ring_write = (ring_write + 1) % RING;
        if (sar.num > 0 && sar.den > 0) sar_aspect = (float)(w * av_q2d(sar) / h);
        else sar_aspect = (float)w / h;
        return true;
    }

    // Ein dekodiertes Bild umrechnen und in den Ring legen.
    // false = Sprung oder Abbruch während des Wartens.
    bool deliver(AVFrame *f, double pts, int cur_serial, SwsContext *&sws) {
        Frame *slot = nullptr;
        while (!abort && serial == cur_serial) {  // Platz im Ring abwarten
            {
                jobs::Lock l(m);
                if (!ring[ring_write].ready) {
                    slot = &ring[ring_write];
                    break;
                }
            }
            usleep(3000);
        }
        if (!slot || serial != cur_serial) return false;
        double t0 = pk::now();
        const int w = f->width, h = f->height, tw = padded_width(w);
        slot->rgba.resize((size_t)tw * h * 4);
        bool bt709 = f->colorspace == AVCOL_SPC_BT709 || (f->colorspace == AVCOL_SPC_UNSPECIFIED && h >= 720);
        bool full = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P;
        yuv::Coef c = yuv::coef(bt709, full);
        if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
            yuv::convert<uint8_t>(f->data[0], f->data[1], f->data[2], f->linesize[0], f->linesize[1], f->linesize[2],
                                  slot->rgba.data(), tw * 4, w, h, c);
        } else if (f->format == AV_PIX_FMT_YUV420P10LE) {
            yuv::convert<uint16_t>(f->data[0], f->data[1], f->data[2], f->linesize[0], f->linesize[1], f->linesize[2],
                                   slot->rgba.data(), tw * 4, w, h, c);
        } else {
            sws = sws_getCachedContext(sws, w, h, (AVPixelFormat)f->format, w, h, AV_PIX_FMT_RGBA, SWS_FAST_BILINEAR,
                                       nullptr, nullptr, nullptr);
            uint8_t *dst[4] = {slot->rgba.data(), nullptr, nullptr, nullptr};
            int dst_ls[4] = {tw * 4, 0, 0, 0};
            if (sws) sws_scale(sws, f->data, f->linesize, 0, h, dst, dst_ls);
        }
        convert_ms = convert_ms * 0.9 + (pk::now() - t0) * 1000 * 0.1;
        jobs::Lock l(m);
        slot->w = w;
        slot->tw = tw;
        slot->h = h;
        slot->pts = pts;
        slot->serial = cur_serial;
        slot->ready = true;
        ring_write = (ring_write + 1) % RING;
        if (f->sample_aspect_ratio.num > 0 && f->sample_aspect_ratio.den > 0)
            sar_aspect = (float)(w * av_q2d(f->sample_aspect_ratio) / h);
        else sar_aspect = (float)w / h;
        return true;
    }

    void video() {
        AVFrame *f = av_frame_alloc();
        AVFrame *held = av_frame_alloc();  // letztes Bild vor dem Sprungziel
        double held_pts = 0;
        bool have_held = false, delivered = false;
        SwsContext *sws = nullptr;
        int cur_serial = serial;
        while (!abort) {
            Pkt k;
            if (!vq.pop(k, abort)) continue;
            if (!k.p && !k.eof) {  // Spulmarke
                if (vdec) avcodec_flush_buffers(vdec);
                if (hw) {
                    hw->reset();
                    av_bsf_flush(bsf);
                    hw_need_ps = true;
                }
                cur_serial = k.serial;
                av_frame_unref(held);
                have_held = delivered = false;
                jobs::Lock l(m);
                for (auto &fr : ring) fr.ready = false;
                ring_read = ring_write = 0;
                continue;
            }
            if (k.serial != cur_serial) {
                if (k.p) av_packet_free(&k.p);
                continue;
            }
            if (hw) {
                bool ok = hw_feed(k.p, cur_serial, delivered, sws);
                const bool eof = !k.p;
                if (k.p) av_packet_free(&k.p);
                if (eof && ok) vdone = true;
                continue;
            }
            if (!vdec) {
                if (k.p) av_packet_free(&k.p);
                continue;
            }
            int r = avcodec_send_packet(vdec, k.p);  // k.p == nullptr: Ende -> leeren
            if (k.p) av_packet_free(&k.p);
            if (r < 0 && r != AVERROR(EAGAIN) && r != AVERROR_EOF) continue;
            while (!abort) {
                r = avcodec_receive_frame(vdec, f);
                if (r == AVERROR_EOF) {
                    // Sprung hinter das letzte Bild (Ton länger als Video): letztes zeigen
                    if (!delivered && have_held) delivered = deliver(held, held_pts, cur_serial, sws);
                    vdone = true;
                    break;
                }
                if (r < 0) break;
                int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
                double pts = ts == AV_NOPTS_VALUE ? 0 : ts * av_q2d(vtb);
                if (fmt->start_time != AV_NOPTS_VALUE) pts -= fmt->start_time / (double)AV_TIME_BASE;
                if (pts < discard_before - 0.04) {
                    av_frame_unref(held);
                    av_frame_move_ref(held, f);
                    held_pts = pts;
                    have_held = true;
                    continue;
                }
                bool ok = deliver(f, pts, cur_serial, sws);
                av_frame_unref(f);
                if (!ok) break;
                delivered = true;
                // Hinkt die Dekodierung hinterher? Dann Filter sparen.
                if (pts < clock() - 0.3 && have_audio) {
                    if (++late_decode == 12 && vdec->skip_loop_filter != AVDISCARD_ALL) {
                        vdec->skip_loop_filter = AVDISCARD_ALL;
                        pk::log("player: Dekodierung zu langsam - Deblocking aus");
                    }
                }
            }
        }
        sws_freeContext(sws);
        av_frame_free(&held);
        av_frame_free(&f);
    }

    // --- Ton ----------------------------------------------------------------------------
    void audio() {
        AVFrame *f = av_frame_alloc();
        SwrContext *swr = nullptr;
        std::vector<int16_t> out;
        int cur_serial = serial;
        int cur_stream = astream;
        while (!abort) {
            if (owner->paused_) {
                usleep(10000);
                continue;
            }
            Pkt k;
            if (!aq.pop(k, abort)) {
                if (adone && vdone) usleep(10000);
                continue;
            }
            if (!k.p && !k.eof) {
                cur_serial = k.serial;
                if (astream != cur_stream) {  // Spurwechsel
                    avcodec_free_context(&adec);
                    open_codec(astream, adec, false);
                    if (adec) atb = fmt->streams[astream]->time_base;
                    cur_stream = astream;
                    swr_free(&swr);
                } else if (adec) {
                    avcodec_flush_buffers(adec);
                }
                swr_free(&swr);
                continue;
            }
            if (k.serial != cur_serial || !adec) {
                if (k.p) av_packet_free(&k.p);
                continue;
            }
            int r = avcodec_send_packet(adec, k.p);
            if (k.p) av_packet_free(&k.p);
            if (r < 0 && r != AVERROR(EAGAIN) && r != AVERROR_EOF) continue;
            while (!abort) {
                r = avcodec_receive_frame(adec, f);
                if (r == AVERROR_EOF) {
                    adone = true;
                    break;
                }
                if (r < 0) break;
                if (!swr) {
                    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
                    swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_S16, pk::AUDIO_RATE, &f->ch_layout,
                                        (AVSampleFormat)f->format, f->sample_rate, 0, nullptr);
                    if (!swr || swr_init(swr) < 0) {
                        swr_free(&swr);
                        av_frame_unref(f);
                        break;
                    }
                }
                int64_t ts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
                double pts = ts == AV_NOPTS_VALUE ? -1 : ts * av_q2d(atb);
                if (pts >= 0 && fmt->start_time != AV_NOPTS_VALUE) pts -= fmt->start_time / (double)AV_TIME_BASE;
                int max_out = (int)av_rescale_rnd(f->nb_samples, pk::AUDIO_RATE, f->sample_rate, AV_ROUND_UP) + 256;
                out.resize((size_t)max_out * 2);
                uint8_t *o = (uint8_t *)out.data();
                int n = swr_convert(swr, &o, max_out, (const uint8_t **)f->extended_data, f->nb_samples);
                av_frame_unref(f);
                if (n <= 0) continue;
                double dur = n / (double)pk::AUDIO_RATE;
                // Nach dem Spulen: Ton vor dem Ziel verwerfen
                double from = discard_before;
                if (pts >= 0 && pts + dur < from) continue;
                int skip = 0;
                if (pts >= 0 && pts < from) skip = std::min(n, (int)((from - pts) * pk::AUDIO_RATE));
                if (skip >= n) continue;
                pk::audio_write(out.data() + skip * 2, n - skip);
                if (pts >= 0 && serial == cur_serial) {
                    jobs::Lock l(m);
                    clock_pts = pts + dur - pk::audio_latency();
                    clock_time = pk::now();
                }
            }
        }
        swr_free(&swr);
        av_frame_free(&f);
    }

    // --- Untertitel ----------------------------------------------------------------------
    void subtitles() {
        int cur_serial = serial;
        int cur_stream = -1;
        while (!abort) {
            Pkt k;
            if (!sq.pop(k, abort)) continue;
            if (!k.p) {
                cur_serial = k.serial;
                if (sstream != cur_stream) {
                    avcodec_free_context(&sdec);
                    if (sstream >= 0) open_codec(sstream, sdec, false);
                    cur_stream = sstream;
                } else if (sdec) {
                    avcodec_flush_buffers(sdec);
                }
                continue;
            }
            if (k.serial != cur_serial || !sdec) {
                av_packet_free(&k.p);
                continue;
            }
            AVSubtitle sub;
            int got = 0;
            AVRational tb = fmt->streams[k.p->stream_index]->time_base;
            double pts = k.p->pts != AV_NOPTS_VALUE ? k.p->pts * av_q2d(tb) : 0;
            if (fmt->start_time != AV_NOPTS_VALUE) pts -= fmt->start_time / (double)AV_TIME_BASE;
            double dur = k.p->duration > 0 ? k.p->duration * av_q2d(tb) : 4.0;
            if (avcodec_decode_subtitle2(sdec, &sub, &got, k.p) >= 0 && got) {
                std::string text;
                for (unsigned i = 0; i < sub.num_rects; i++) {
                    AVSubtitleRect *r = sub.rects[i];
                    std::string t;
                    if (r->type == SUBTITLE_ASS && r->ass) t = ass_text(r->ass);
                    else if (r->type == SUBTITLE_TEXT && r->text) t = r->text;
                    if (!t.empty()) text += (text.empty() ? "" : "\n") + t;
                }
                if (sub.end_display_time > 0) dur = (sub.end_display_time - sub.start_display_time) / 1000.0;
                if (!text.empty()) {
                    jobs::Lock l(m);
                    cues.push_back(Cue{pts, pts + dur, text});
                    if (cues.size() > 200) cues.erase(cues.begin());
                }
                avsubtitle_free(&sub);
            }
            av_packet_free(&k.p);
        }
        avcodec_free_context(&sdec);
    }

    // --- Öffnen ---------------------------------------------------------------------------
    void open_thread() {
        bool http = url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
        fmt = avformat_alloc_context();
        fmt->interrupt_callback.callback = interrupt;
        fmt->interrupt_callback.opaque = this;
        if (http) {
            stream.reset(new HttpStream(url, headers));
            std::string err;
            if (!stream->open(err)) {
                fail("Video nicht erreichbar: " + err);
                return;
            }
            const int bufsize = 256 * 1024;
            avio = avio_alloc_context((unsigned char *)av_malloc(bufsize), bufsize, 0, stream.get(), io_read, nullptr,
                                      io_seek);
            fmt->pb = avio;
            fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
        }
        if (avformat_open_input(&fmt, http ? nullptr : url.c_str(), nullptr, nullptr) < 0) {
            fmt = nullptr;
            fail("Dateiformat wird nicht unterstützt");
            return;
        }
        fmt->probesize = 8 * 1024 * 1024;
        if (avformat_find_stream_info(fmt, nullptr) < 0) pk::log("player: find_stream_info unvollständig");
        if (abort) return;
        duration = fmt->duration > 0 ? fmt->duration / (double)AV_TIME_BASE : 0;
        vstream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        // Ton: deutsch bevorzugt, sonst Standard
        int best_audio = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, vstream, nullptr, 0);
        int german = -1, forced_sub = -1;
        for (unsigned i = 0; i < fmt->nb_streams; i++) {
            AVStream *st = fmt->streams[i];
            if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
                atracks.push_back(Track{(int)i, lang_label(st, "Tonspur")});
                if (german < 0 && is_german(st)) german = (int)i;
            } else if (st->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE) {
                AVCodecID id = st->codecpar->codec_id;
                bool text = id == AV_CODEC_ID_SUBRIP || id == AV_CODEC_ID_ASS || id == AV_CODEC_ID_SSA ||
                            id == AV_CODEC_ID_MOV_TEXT || id == AV_CODEC_ID_WEBVTT || id == AV_CODEC_ID_TEXT;
                if (!text) continue;  // Bild-Untertitel (PGS/VobSub) noch nicht
                stracks.push_back(Track{(int)i, lang_label(st, "Untertitel")});
                if (forced_sub < 0 && (st->disposition & AV_DISPOSITION_FORCED) && is_german(st)) forced_sub = (int)i;
            }
        }
        astream = german >= 0 ? german : best_audio;
        sstream = forced_sub;
        want_astream = astream;
        want_sstream = sstream;
        if (vstream < 0) {
            fail("Keine Videospur gefunden");
            return;
        }
        open_hw();
        if (!open_codec(vstream, vdec, true) && !hw) {
            fail(std::string("Videoformat nicht unterstützt: ") +
                 avcodec_get_name(fmt->streams[vstream]->codecpar->codec_id));
            return;
        }
        vtb = fmt->streams[vstream]->time_base;
        if (astream >= 0 && open_codec(astream, adec, false)) {
            atb = fmt->streams[astream]->time_base;
            have_audio = pk::audio_open();
        }
        if (sstream >= 0) open_codec(sstream, sdec, false);
        AVStream *vs = fmt->streams[vstream];
        pk::log("player: %s %dx%d, Ton %s, Dauer %.0f s", avcodec_get_name(vs->codecpar->codec_id), vs->codecpar->width,
                vs->codecpar->height, astream >= 0 ? avcodec_get_name(fmt->streams[astream]->codecpar->codec_id) : "-",
                duration);
        // Startposition
        if (start > 1) {
            seek_to = start;
            seek_req = true;
        } else {
            set_clock(0);
            discard_before = 0;
        }
        if (!have_audio) {
            jobs::Lock l(m);
            clock_time = pk::now();
        }
        state = PLAYING;
        spawn([](Impl *d) { d->demux(); });
        spawn([](Impl *d) { d->video(); });
        if (have_audio) spawn([](Impl *d) { d->audio(); });
        spawn([](Impl *d) { d->subtitles(); });
    }

    void spawn(void (*fn)(Impl *)) {
        struct Arg {
            Impl *d;
            void (*fn)(Impl *);
        };
        threads++;
        bool ok = jobs::spawn(
            [](void *p) -> void * {
                Arg a = *(Arg *)p;
                delete (Arg *)p;
                a.fn(a.d);
                a.d->threads--;
                return nullptr;
            },
            new Arg{this, fn}, 1024 * 1024);
        if (!ok) threads--;
    }

    void shutdown() {
        abort = true;
        if (stream) stream->abort();
        while (threads.load() > 0) usleep(5000);
        vq.clear();
        aq.clear();
        sq.clear();
        hw.reset();
        av_bsf_free(&bsf);
        avcodec_free_context(&vdec);
        avcodec_free_context(&adec);
        avcodec_free_context(&sdec);
        if (fmt) avformat_close_input(&fmt);
        if (avio) {
            av_freep(&avio->buffer);
            avio_context_free(&avio);
        }
        stream.reset();
        if (have_audio) pk::audio_close();
    }
};

Player::Player() {}

Player::~Player() { close(); }

void Player::open(const std::string &url, const std::vector<std::string> &headers, double start) {
    close();
    d_.reset(new Impl);
    d_->owner = this;
    d_->url = url;
    d_->headers = headers;
    d_->start = start;
    d_->state = OPENING;
    paused_ = false;
    d_->spawn([](Impl *d) { d->open_thread(); });
}

void Player::close() {
    if (!d_) return;
    d_->shutdown();
    d_.reset();
    gfx::texture_free(tex_[0]);
    gfx::texture_free(tex_[1]);
    cur_ = 0;
    smooth_wall_ = 0;
}

void Player::update() {
    if (!d_ || d_->state != PLAYING) return;
    Impl &d = *d_;
    // Anzeige-Uhr: läuft mit der echten Zeit weiter und wird nur sanft an die
    // Ton-Uhr angeglichen. Die Ton-Uhr springt in Blöcken (Ausgabe blockweise),
    // direkt genutzt wären dann mehrere Bilder auf einmal fällig und würden verworfen.
    double raw_clock = d.clock();
    double wall = pk::now();
    bool paused;
    {
        jobs::Lock l(d.m);
        paused = d.paused_pos >= 0;
    }
    if (smooth_wall_ <= 0 || paused) {
        smooth_clock_ = raw_clock;
    } else {
        smooth_clock_ += wall - smooth_wall_;
        double diff = raw_clock - smooth_clock_;
        if (std::fabs(diff) > 0.3) smooth_clock_ = raw_clock;  // Sprung (Spulen, Stocken)
        else smooth_clock_ += diff * 0.03;
        if (std::fabs(diff) > clock_jitter_) clock_jitter_ = std::fabs(diff);
    }
    smooth_wall_ = wall;
    double now_clock = smooth_clock_;
    Frame *show = nullptr;
    {
        jobs::Lock l(d.m);
        // Alle fälligen Bilder überspringen bis auf das jüngste. Das erste Bild
        // nach dem Start oder einem Sprung kommt sofort (auch in der Pause).
        while (d.ring[d.ring_read].ready) {
            Frame &fr = d.ring[d.ring_read];
            bool first = fr.serial != d.shown_serial;
            if (!first && fr.pts > now_clock + 0.005) break;
            if (show) {
                show->ready = false;  // überholt
                d.dropped++;
            }
            show = &fr;
            d.ring_read = (d.ring_read + 1) % RING;
            if (first) break;
        }
        if (show) d.shown_serial = show->serial;
    }
    // Messwerte fürs Protokoll (alle 5 s): Abstand der Aufrufe und Hochladezeit
    static double m_last = 0, m_log = 0, m_gap_max = 0, m_up_sum = 0, m_up_max = 0;
    static int m_calls = 0, m_ups = 0;
    // Hochlade-Verfahren: die ersten 20 s je 5 s eines ausprobieren, dann das schnellste behalten.
    struct Method { const char *name; int mode; bool pingpong; };
    static const Method METHODS[] = {{"SubImage", 0, false}, {"TexImage neu", 1, false},
                                     {"SubImage 2 Texturen", 0, true}, {"TexImage 2 Texturen", 1, true}};
    const int NM = 4;
    static int method = 0, probing = NM;  // Probelauf aus: seit dem Auffüllen auf 32 Pixel unnötig
    static double best_ms[4];
    {
        double t0 = pk::now();
        if (m_last > 0) m_gap_max = std::max(m_gap_max, t0 - m_last);
        m_last = t0;
        m_calls++;
        if (m_log == 0) m_log = t0;
        if (t0 - m_log >= 5) {
            double avg = m_ups ? m_up_sum / m_ups * 1000 : 0;
            pk::log("Messung [%s]: %s | %d Durchläufe/5s, längste Pause %.0f ms, Hochladen %.1f ms (max %.1f) bei %d Bildern, Ton-Uhr weicht bis %.0f ms ab",
                    METHODS[method].name, stats().c_str(), m_calls, m_gap_max * 1000, avg, m_up_max * 1000, m_ups,
                    clock_jitter_ * 1000);
            clock_jitter_ = 0;
            if (probing < NM && m_ups > 0) {
                best_ms[probing] = avg;
                probing++;
                if (probing < NM) {
                    method = probing;
                } else {
                    method = 0;
                    for (int i = 1; i < NM; i++)
                        if (best_ms[i] < best_ms[method]) method = i;
                    pk::log("Hochladen: nehme %s (%.1f ms)", METHODS[method].name, best_ms[method]);
                }
                gfx::set_upload_mode(METHODS[method].mode);
            }
            m_log = t0;
            m_calls = m_ups = 0;
            m_gap_max = m_up_sum = m_up_max = 0;
        }
    }
    if (show) {
        double u0 = pk::now();
        int target = METHODS[method].pingpong ? 1 - cur_ : cur_;
        gfx::texture_update(tex_[target], show->tw, show->h, show->rgba.data());
        cur_ = target;
        u1_ = show->tw > 0 ? (float)show->w / show->tw : 1.0f;
        double u = pk::now() - u0;
        m_up_sum += u;
        m_up_max = std::max(m_up_max, u);
        m_ups++;
        d.last_shown = show->pts;
        d.shown++;
        jobs::Lock l(d.m);
        show->ready = false;
    }
    // Ohne Ton läuft die Uhr frei; Ende erkennen
    if (d.demux_eof && d.vdone && (!d.have_audio || d.adone)) {
        jobs::Lock l(d.m);
        bool empty = true;
        for (auto &fr : d.ring) empty = empty && !fr.ready;
        if (empty) d.state = ENDED;
    }
}

float Player::aspect() const {
    if (!d_) return 16.0f / 9.0f;
    jobs::Lock l(d_->m);
    return d_->sar_aspect;
}

Player::State Player::state() const { return d_ ? (State)d_->state.load() : IDLE; }

std::string Player::error() const {
    if (!d_) return "";
    jobs::Lock l(d_->m);
    return d_->error;
}

bool Player::buffering() const {
    if (!d_) return false;
    if (d_->state == OPENING) return true;
    if (d_->seek_req) return true;
    if (d_->stream && d_->stream->waiting()) {
        jobs::Lock l(d_->m);
        bool any = false;
        for (auto &fr : d_->ring) any = any || fr.ready;
        return !any;
    }
    return false;
}

double Player::position() const {
    if (!d_) return 0;
    double p = d_->seek_req ? d_->seek_to.load() : d_->clock();
    return std::max(0.0, std::min(p, d_->duration > 0 ? d_->duration : p));
}

double Player::duration() const { return d_ ? d_->duration : 0; }

void Player::set_paused(bool p) {
    if (!d_ || p == paused_) return;
    jobs::Lock l(d_->m);
    if (p) {
        double t = pk::now();
        d_->paused_pos = d_->clock_pts + std::min(t - d_->clock_time, d_->have_audio ? 0.5 : 1e9);
    } else {
        d_->clock_pts = d_->paused_pos;
        d_->clock_time = pk::now();
        d_->paused_pos = -1;
    }
    paused_ = p;
}

void Player::seek(double s) {
    if (!d_ || d_->state != PLAYING) return;
    if (d_->duration > 0) s = std::min(s, d_->duration - 1);
    d_->seek_to = std::max(0.0, s);
    d_->seek_req = true;
}

std::vector<Player::Track> Player::audio_tracks() const {
    if (!d_) return {};
    jobs::Lock l(d_->m);
    return d_->atracks;
}

std::vector<Player::Track> Player::subtitle_tracks() const {
    if (!d_) return {};
    jobs::Lock l(d_->m);
    return d_->stracks;
}

int Player::audio_track() const { return d_ ? d_->want_astream.load() : -1; }
int Player::subtitle_track() const {
    if (!d_) return -1;
    if (d_->use_external) return -2;
    return d_->want_sstream.load();
}

void Player::select_audio(int stream) {
    if (!d_ || stream == d_->want_astream) return;
    d_->want_astream = stream;
    seek(position());  // über die Spulmarke umschalten
}

void Player::select_subtitle(int stream) {
    if (!d_) return;
    d_->use_external = stream == -2;
    if (stream == -2) return;
    if (stream == d_->want_sstream) return;
    d_->want_sstream = stream;
    seek(position());
}

std::string Player::subtitle_text() const {
    if (!d_) return "";
    double t = position();
    jobs::Lock l(d_->m);
    const std::vector<Cue> &list = d_->use_external ? d_->external : d_->cues;
    if (!d_->use_external && d_->want_sstream < 0) return "";
    for (auto &c : list)
        if (t >= c.start && t <= c.end) return c.text;
    return "";
}

void Player::set_external_subtitles(const std::string &srt) {
    if (!d_) return;
    auto cues = parse_srt(srt);
    jobs::Lock l(d_->m);
    d_->external = std::move(cues);
}

std::string Player::stats() const {
    if (!d_) return "";
    char buf[256];
    double ahead = d_->stream ? d_->stream->buffered_ahead() : 0;
    snprintf(buf, sizeof buf, "%s  Bilder %d  verworfen %d  Umrechnung %.1f ms  Puffer %.0f MB  A/V %+.0f ms",
             d_->hw_active ? "Hardware" : "Software", d_->shown.load(), d_->dropped.load(), d_->convert_ms.load(), ahead,
             (d_->last_shown - d_->clock()) * 1000);
    return buf;
}
