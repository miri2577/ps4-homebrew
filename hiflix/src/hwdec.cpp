#include "hwdec.h"

#include "pk.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <deque>
#include <vector>

namespace hwdec {

namespace {

// (PC-Ersatz) FFmpeg gibt Bilder in Anzeigereihenfolge aus, aber ohne unsere
// Zeitstempel. Jedes ausgegebene Bild bekommt deshalb den kleinsten noch
// offenen Eingabe-Zeitstempel (bei B-Bildern ist die Eingabe nicht sortiert).
class PtsQueue {
public:
    void push(int64_t pts) {
        q_.insert(pts);
        while (q_.size() > 48) q_.erase(q_.begin());  // verlorene Bilder nicht ewig mitschleppen
    }
    int64_t pop(int64_t fallback) {
        if (q_.empty()) return fallback;
        int64_t v = *q_.begin();
        q_.erase(q_.begin());
        return v;
    }
    void clear() { q_.clear(); }

private:
    std::multiset<int64_t> q_;
};

int bits_of(const AVCodecParameters *par) {
    const AVPixFmtDescriptor *d = av_pix_fmt_desc_get((AVPixelFormat)par->format);
    if (d) return d->comp[0].depth;
    return par->bits_per_raw_sample > 0 ? par->bits_per_raw_sample : 8;
}

// 4:2:0 mit 8 oder 10 Bit: das, was die Dekoder können
bool supported_format(const AVCodecParameters *par, std::string &why) {
    if (par->codec_id != AV_CODEC_ID_H264 && par->codec_id != AV_CODEC_ID_HEVC) {
        why = std::string("Codec ") + avcodec_get_name(par->codec_id) + " nicht in Hardware";
        return false;
    }
    const AVPixFmtDescriptor *d = av_pix_fmt_desc_get((AVPixelFormat)par->format);
    if (d && (d->log2_chroma_w != 1 || d->log2_chroma_h != 1)) {
        why = std::string("Farbformat ") + d->name + " nicht in Hardware";
        return false;
    }
    int bits = bits_of(par);
    if (bits > 10 || (par->codec_id == AV_CODEC_ID_H264 && bits > 8)) {
        why = "H.264 mit " + std::to_string(bits) + " Bit nicht in Hardware";
        return false;
    }
    if (par->width <= 0 || par->height <= 0) {
        why = "Bildgröße unbekannt";
        return false;
    }
    return true;
}

}  // namespace

#if defined(PK_PS4)
}  // namespace hwdec

#include <orbis/Sysmodule.h>
#include <orbis/libkernel.h>

namespace hwdec {
namespace {

// --- libSceVideodec2 ---------------------------------------------------------------
// Strukturen nach dem nachgebauten Header von shadPS4, auf der PS4 Pro bestätigt
// vom jaja-video-player (MIT). Codec-Nummern: H.264 = 1, HEVC = 974921.

struct VdCfg {
    uint64_t this_size;
    uint32_t resource_type;
    uint32_t codec_type;
    uint32_t profile;
    uint32_t max_level;
    int32_t max_frame_width;
    int32_t max_frame_height;
    int32_t max_dpb_frame_count;
    uint32_t decode_pipeline_depth;
    void *compute_queue;
    uint64_t cpu_affinity_mask;
    int32_t cpu_thread_priority;
    bool optimize_progressive_video;
    bool check_memory_type;
    uint8_t reserved0, reserved1;
    void *extra_config_info;
};
static_assert(sizeof(VdCfg) == 0x48, "VdCfg");

struct VdMem {
    uint64_t this_size;
    uint64_t cpu_memory_size;
    void *cpu_memory;
    uint64_t gpu_memory_size;
    void *gpu_memory;
    uint64_t cpu_gpu_memory_size;
    void *cpu_gpu_memory;
    uint64_t max_frame_buffer_size;
    uint32_t frame_buffer_alignment;
    uint32_t reserved0;
};
static_assert(sizeof(VdMem) == 0x48, "VdMem");

struct VdIn {
    uint64_t this_size;
    void *au_data;
    uint64_t au_size;
    uint64_t pts_data;
    uint64_t dts_data;
    uint64_t attached_data;
};
static_assert(sizeof(VdIn) == 0x30, "VdIn");

struct VdOut {
    uint64_t this_size;
    bool is_valid;
    bool is_error_frame;
    uint8_t picture_count;
    uint32_t codec_type;
    uint32_t frame_width;
    uint32_t frame_pitch;
    uint32_t frame_height;
    void *frame_buffer;
    uint64_t frame_buffer_size;
    uint32_t frame_format;
    uint32_t frame_pitch_in_bytes;
};
static_assert(sizeof(VdOut) == 0x38, "VdOut");

struct VdFb {
    uint64_t this_size;
    void *frame_buffer;
    uint64_t frame_buffer_size;
    bool is_accepted;
};
static_assert(sizeof(VdFb) == 0x20, "VdFb");

struct VdCqMem {
    uint64_t this_size;
    uint64_t cpu_gpu_memory_size;
    void *cpu_gpu_memory;
};
static_assert(sizeof(VdCqMem) == 0x18, "VdCqMem");

struct VdCqCfg {
    uint64_t this_size;
    uint16_t pipe_id, queue_id;
    bool check_memory_type;
    uint8_t r0;
    uint16_t r1;
};
static_assert(sizeof(VdCqCfg) == 0x10, "VdCqCfg");

struct Lib {
    int (*query)(const VdCfg *, VdMem *) = nullptr;
    int (*query_hevc)(const VdCfg *, VdMem *) = nullptr;
    int (*create)(const VdCfg *, const VdMem *, void **) = nullptr;
    int (*create_hevc)(const VdCfg *, const VdMem *, void **) = nullptr;
    int (*destroy)(void *) = nullptr;
    int (*decode)(void *, const VdIn *, VdFb *, VdOut *) = nullptr;
    int (*flush)(void *, VdFb *, VdOut *) = nullptr;
    int (*cq_query)(VdCqMem *) = nullptr;
    int (*cq_alloc)(const VdCqCfg *, const VdCqMem *, void **) = nullptr;
    int (*cq_release)(void *) = nullptr;
    bool ok = false;
};

OrbisKernelModule find_module() {
    OrbisKernelModule list[256];
    size_t n = 0;
    if (sceKernelGetModuleList(list, 256, &n) != 0) return 0;
    n = std::min<size_t>(n, 256);
    for (size_t i = 0; i < n; i++) {
        OrbisKernelModuleInfo info;
        memset(&info, 0, sizeof info);
        info.size = sizeof info;
        if (sceKernelGetModuleInfo(list[i], &info) == 0 && strstr(info.name, "ideodec2")) return list[i];
    }
    return 0;
}

// Das Modul über die Systemmodul-Nummer laden und die Funktionen per dlsym
// holen. Direkt dagegen linken beendet die App beim Start (jaja-Erfahrung).
const Lib &lib() {
    static Lib L;
    static std::once_flag once;
    std::call_once(once, [] {
        OrbisKernelModule h = find_module();
        if (!h) {
            int r = sceSysmoduleLoadModule((OrbisSysModule)0xCF);  // libSceVideodec2
            pk::log("hwdec: Systemmodul Videodec2 -> 0x%x", r);
            h = find_module();
        }
        if (!h) {
            pk::log("hwdec: Videodec2 nicht gefunden");
            return;
        }
        auto sym = [&](const char *name) {
            void *a = nullptr;
            sceKernelDlsym((int32_t)h, name, &a);
            if (!a) pk::log("hwdec: %s fehlt", name);
            return a;
        };
        L.query = (decltype(L.query))sym("sceVideodec2QueryDecoderMemoryInfo");
        L.query_hevc = (decltype(L.query_hevc))sym("sceVideodec2QueryHevcDecoderMemoryInfo");
        L.create = (decltype(L.create))sym("sceVideodec2CreateDecoder");
        L.create_hevc = (decltype(L.create_hevc))sym("sceVideodec2CreateHevcDecoder");
        L.destroy = (decltype(L.destroy))sym("sceVideodec2DeleteDecoder");
        L.decode = (decltype(L.decode))sym("sceVideodec2Decode");
        L.flush = (decltype(L.flush))sym("sceVideodec2Flush");
        L.cq_query = (decltype(L.cq_query))sym("sceVideodec2QueryComputeMemoryInfo");
        L.cq_alloc = (decltype(L.cq_alloc))sym("sceVideodec2AllocateComputeQueue");
        L.cq_release = (decltype(L.cq_release))sym("sceVideodec2ReleaseComputeQueue");
        L.ok = (L.query || L.query_hevc) && (L.create || L.create_hevc) && L.decode && L.flush && L.destroy;
    });
    return L;
}

// Direktspeicher. type 0 = WB "onion" (für die CPU), 3 = WC "garlic" (für die GPU).
struct DirectMem {
    void *addr = nullptr;
    off_t phys = 0;
    size_t size = 0;

    bool alloc(int type, size_t want) {
        const size_t a = 0x200000;
        size = (std::max<size_t>(want, 1) + a - 1) & ~(a - 1);
        if (sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), size, a, type, &phys) != 0) {
            size = 0;
            return false;
        }
        if (sceKernelMapDirectMemory(&addr, size, 0x33, 0, phys, a) != 0) {
            sceKernelReleaseDirectMemory(phys, size);
            addr = nullptr;
            size = 0;
            return false;
        }
        return true;
    }
    void free() {
        if (addr) sceKernelMunmap(addr, size);
        if (size) sceKernelReleaseDirectMemory(phys, size);
        addr = nullptr;
        size = 0;
    }
};

constexpr int POOL = 8;                       // Ausgabepuffer: Sortierfenster + Reserve
constexpr int REORDER = 4;                    // Bilder, die wir zum Sortieren zurückhalten
constexpr size_t AU_MAX = 8u * 1024 * 1024;  // größte Zugriffseinheit

class Ps4Decoder : public Decoder {
public:
    ~Ps4Decoder() override {
        const Lib &L = lib();
        if (dec_) L.destroy(dec_);
        if (cq_ && L.cq_release) L.cq_release(cq_);
        for (auto &m : mem_) m.free();
    }

    bool init(const AVCodecParameters *par, std::string &why) {
        const Lib &L = lib();
        if (!L.ok) {
            why = "libSceVideodec2 nicht verfügbar";
            return false;
        }
        avc_ = par->codec_id == AV_CODEC_ID_H264;
        bits_ = bits_of(par);
        w_ = par->width;
        h_ = par->height;
        // Platz für 1080p reicht der Slim; größer nur, wenn der Strom es braucht
        max_w_ = std::max(1920, (w_ + 15) & ~15);
        max_h_ = std::max(1088, (h_ + 15) & ~15);

        // Der Dekoder läuft auf einer Compute-Queue der GPU
        if (L.cq_query && L.cq_alloc) {
            VdCqMem cqm{};
            cqm.this_size = sizeof cqm;
            if (L.cq_query(&cqm) == 0 && mem(0, cqm.cpu_gpu_memory_size, cqm.cpu_gpu_memory)) {
                for (int pipe = 4; pipe >= 0 && !cq_; pipe--)
                    for (int q = 7; q >= 0 && !cq_; q--) {
                        VdCqCfg qc{};
                        qc.this_size = sizeof qc;
                        qc.pipe_id = (uint16_t)pipe;
                        qc.queue_id = (uint16_t)q;
                        qc.check_memory_type = true;
                        void *queue = nullptr;
                        if (L.cq_alloc(&qc, &cqm, &queue) == 0) cq_ = queue;
                    }
            }
            pk::log("hwdec: Compute-Queue %s", cq_ ? "ok" : "nicht verfügbar");
        }
        if (!make_decoder()) {
            why = "Dekoder lehnt alle Einstellungen ab";
            return false;
        }
        void *au = nullptr;
        if (!mem(0, AU_MAX, au)) {
            why = "kein Direktspeicher für Eingabe";
            return false;
        }
        au_ = (uint8_t *)au;
        fb_size_ = (vmem_.max_frame_buffer_size + 0xFFFF) & ~(size_t)0xFFFF;
        for (auto &p : pool_) {
            void *b = nullptr;
            if (!mem(0, fb_size_, b)) {
                why = "kein Direktspeicher für Bilder";
                return false;
            }
            p = (uint8_t *)b;
        }
        pk::log("hwdec: %s-Dekoder bereit, %dx%d %d Bit, Bildpuffer %zu KB", avc_ ? "H.264" : "HEVC", w_, h_, bits_,
                fb_size_ / 1024);
        return true;
    }

    bool decode(const uint8_t *au, size_t n, int64_t pts, const Output &out) override {
        if (!dec_ || n == 0 || n > AU_MAX) return false;
        memcpy(au_, au, n);
        fifo_.push_back(pts);
        VdIn in{};
        in.this_size = sizeof in;
        in.au_data = au_;
        in.au_size = n;
        in.pts_data = in.dts_data = index_++;
        VdFb fb = next_fb();
        VdOut o{};
        o.this_size = sizeof o;
        int r = lib().decode(dec_, &in, &fb, &o);
        if (r != 0) {
            if (!fifo_.empty()) fifo_.pop_back();
            if (errors_++ < 10) pk::log("hwdec: Decode -> 0x%x (%zu Bytes)", r, n);
            return false;
        }
        emit(o, pts, out);
        while ((int)held_.size() > REORDER) release_one(out);
        return true;
    }

    void drain(const Output &out) override {
        if (!dec_) return;
        for (int i = 0; i < 32; i++) {
            VdFb fb = next_fb();
            VdOut o{};
            o.this_size = sizeof o;
            if (lib().flush(dec_, &fb, &o) != 0 || !o.is_valid) break;
            emit(o, last_pts_, out);
        }
        while (!held_.empty()) release_one(out);
    }

    // Nach dem Spulen einen frischen Dekoder auf demselben Speicher anlegen
    void reset() override {
        if (dec_) lib().destroy(dec_);
        dec_ = nullptr;
        fifo_.clear();
        held_.clear();
        last_out_ = INT64_MIN;
        make_decoder();
    }

    const char *name() const override { return "PS4-Hardware"; }

private:
    bool mem(int type, size_t size, void *&addr) {
        DirectMem m;
        if (!m.alloc(type, size)) {
            pk::log("hwdec: Direktspeicher %zu KB (Typ %d) fehlgeschlagen", size / 1024, type);
            return false;
        }
        addr = m.addr;
        mem_.push_back(m);
        return true;
    }

    // Profile und Stufen durchprobieren: H.264 ist nicht dokumentiert, die
    // erste Einstellung, die die Hardware annimmt, gewinnt.
    bool make_decoder() {
        const Lib &L = lib();
        static const uint32_t hevc_levels[] = {153, 123};
        static const uint32_t avc_profiles[] = {100, 77, 66, 1, 2, 0};
        static const uint32_t avc_levels[] = {51, 42, 41, 40, 50, 0};
        const int np = avc_ ? 6 : 2, nl = avc_ ? 6 : 2;
        for (uint32_t rt = 1; rt <= 2 && !dec_; rt++)
            for (int pi = 0; pi < np && !dec_; pi++)
                for (int li = 0; li < nl && !dec_; li++) {
                    VdCfg c{};
                    c.this_size = sizeof c;
                    c.resource_type = rt;
                    c.codec_type = avc_ ? 1 : 974921;
                    c.profile = avc_ ? avc_profiles[pi] : (bits_ > 8 ? (pi == 0 ? 2 : 1) : (pi == 0 ? 1 : 2));
                    c.max_level = avc_ ? avc_levels[li] : hevc_levels[li];
                    c.max_frame_width = max_w_;
                    c.max_frame_height = max_h_;
                    c.max_dpb_frame_count = avc_ ? 16 : 8;
                    c.decode_pipeline_depth = 1;  // mehr zerstört Zwischenbilder (jaja)
                    c.compute_queue = cq_;
                    c.cpu_affinity_mask = 0x3F;
                    c.cpu_thread_priority = -1;
                    c.optimize_progressive_video = true;
                    c.check_memory_type = true;
                    VdMem q{};
                    q.this_size = sizeof q;
                    int r = avc_ ? (L.query ? L.query(&c, &q) : -1)
                                 : (L.query_hevc ? L.query_hevc(&c, &q) : L.query(&c, &q));
                    if (r != 0) continue;
                    if (!vmem_.cpu_memory) {  // Speicher nur beim ersten Mal
                        vmem_ = q;
                        void *a = nullptr, *b = nullptr, *cc = nullptr;
                        if (!mem(0, q.cpu_memory_size, a) || !mem(3, q.gpu_memory_size, b) ||
                            !mem(0, q.cpu_gpu_memory_size, cc))
                            return false;
                        vmem_.cpu_memory = a;
                        vmem_.gpu_memory = b;
                        vmem_.cpu_gpu_memory = cc;
                    }
                    void *d = nullptr;
                    int cr = avc_ ? (L.create ? L.create(&c, &vmem_, &d) : -1)
                                  : (L.create_hevc ? L.create_hevc(&c, &vmem_, &d) : L.create(&c, &vmem_, &d));
                    if (!logged_) pk::log("hwdec: Create rt=%u Profil %u Stufe %u -> 0x%x", rt, c.profile, c.max_level, cr);
                    if (cr == 0 && d) dec_ = d;
                }
        logged_ = true;
        return dec_ != nullptr;
    }

    VdFb next_fb() {
        VdFb fb{};
        fb.this_size = sizeof fb;
        fb.frame_buffer = pool_[next_];
        fb.frame_buffer_size = fb_size_;
        next_ = (next_ + 1) % POOL;
        return fb;
    }

    void emit(const VdOut &o, int64_t fallback, const Output &out) {
        if (!o.is_valid || !o.frame_buffer) return;
        // Die Hardware gibt in Dekodierreihenfolge aus: der Zeitstempel gehört
        // zur ältesten Eingabe. Sortiert wird danach im Fenster held_.
        int64_t pts = fallback;
        if (!fifo_.empty()) {
            pts = fifo_.front();
            fifo_.pop_front();
        }
        last_pts_ = pts;
        if (o.is_error_frame) return;
        if (!first_logged_) {
            first_logged_ = true;
            pk::log("hwdec: erstes Bild %ux%u, Pitch %u (%u Bytes), Format %u", o.frame_width, o.frame_height,
                    o.frame_pitch, o.frame_pitch_in_bytes, o.frame_format);
        }
        Picture p;
        p.y = (const uint8_t *)o.frame_buffer;
        p.pitch = (int)o.frame_pitch_in_bytes;
        const int fh = o.frame_height ? (int)o.frame_height : h_;
        p.uv = p.y + (size_t)p.pitch * fh;  // UV direkt nach den Y-Zeilen (jaja)
        p.w = std::min(w_, (int)(o.frame_width ? o.frame_width : w_));
        p.h = std::min(h_, fh);
        p.bits = bits_;
        p.pts = pts;
        held_.push_back(p);
    }

    // Das Bild mit dem kleinsten Zeitstempel ausgeben; zu spät gekommene verwerfen.
    void release_one(const Output &out) {
        size_t mi = 0;
        for (size_t i = 1; i < held_.size(); i++)
            if (held_[i].pts < held_[mi].pts) mi = i;
        Picture p = held_[mi];
        held_.erase(held_.begin() + (long)mi);
        if (last_out_ != INT64_MIN && p.pts < last_out_) {
            if (late_++ < 10) pk::log("hwdec: Bild außer der Reihe verworfen");
            return;
        }
        last_out_ = p.pts;
        out(p);
    }

    bool avc_ = true;
    int bits_ = 8, w_ = 0, h_ = 0, max_w_ = 1920, max_h_ = 1088;
    void *cq_ = nullptr, *dec_ = nullptr;
    VdMem vmem_{};
    std::vector<DirectMem> mem_;
    uint8_t *au_ = nullptr;
    uint8_t *pool_[POOL] = {};
    size_t fb_size_ = 0;
    int next_ = 0;
    uint64_t index_ = 0;
    int errors_ = 0;
    int64_t last_pts_ = 0;
    std::deque<int64_t> fifo_;
    std::vector<Picture> held_;
    int64_t last_out_ = INT64_MIN;
    int late_ = 0;
    bool logged_ = false, first_logged_ = false;
};

}  // namespace

std::unique_ptr<Decoder> Decoder::create(const AVCodecParameters *par, std::string &why) {
    if (!supported_format(par, why)) return nullptr;
    auto d = std::make_unique<Ps4Decoder>();
    if (!d->init(par, why)) return nullptr;
    return d;
}

#else  // PC

namespace {

// Ersatz für Tests: FFmpeg dekodiert die Annex-B-Einheiten, das Ergebnis wird
// ins Ausgabeformat der PS4 umgepackt (halbplanar, gemeinsamer Pitch).
class FakeDecoder : public Decoder {
public:
    ~FakeDecoder() override {
        av_frame_free(&f_);
        avcodec_free_context(&ctx_);
    }

    bool init(const AVCodecParameters *par, std::string &why) {
        const AVCodec *c = avcodec_find_decoder(par->codec_id);
        if (!c) {
            why = "kein Dekoder";
            return false;
        }
        ctx_ = avcodec_alloc_context3(c);
        // absichtlich ohne extradata: die Parametersätze müssen im Strom stehen
        ctx_->width = par->width;
        ctx_->height = par->height;
        ctx_->thread_count = 0;
        if (avcodec_open2(ctx_, c, nullptr) < 0) {
            why = "Öffnen fehlgeschlagen";
            return false;
        }
        f_ = av_frame_alloc();
        bits_ = bits_of(par);
        return true;
    }

    bool decode(const uint8_t *au, size_t n, int64_t pts, const Output &out) override {
        pts_.push(pts);
        AVPacket *p = av_packet_alloc();
        av_new_packet(p, (int)n);
        memcpy(p->data, au, n);
        int r = avcodec_send_packet(ctx_, p);
        av_packet_free(&p);
        if (r < 0 && r != AVERROR(EAGAIN)) {
            pts_.pop(0);
            return false;
        }
        receive(out);
        return true;
    }

    void drain(const Output &out) override {
        avcodec_send_packet(ctx_, nullptr);
        receive(out);
        avcodec_flush_buffers(ctx_);
    }

    void reset() override {
        avcodec_flush_buffers(ctx_);
        pts_.clear();
    }

    const char *name() const override { return "PC-Ersatz (HIFLIX_FAKE_HW)"; }

private:
    void receive(const Output &out) {
        while (avcodec_receive_frame(ctx_, f_) == 0) {
            const int w = f_->width, h = f_->height, bpp = bits_ > 8 ? 2 : 1;
            const int pitch = ((w * bpp) + 255) & ~255;  // wie die Hardware: aufgerundeter Pitch
            const int fh = (h + 15) & ~15;               // und aufgerundete Höhe
            buf_.assign((size_t)pitch * (fh + fh / 2), 0);
            for (int y = 0; y < h; y++) memcpy(&buf_[(size_t)y * pitch], f_->data[0] + (size_t)y * f_->linesize[0], (size_t)w * bpp);
            uint8_t *uv = &buf_[(size_t)pitch * fh];
            for (int y = 0; y < h / 2; y++) {
                const uint8_t *u = f_->data[1] + (size_t)y * f_->linesize[1], *v = f_->data[2] + (size_t)y * f_->linesize[2];
                uint8_t *d = uv + (size_t)y * pitch;
                if (bpp == 1)
                    for (int x = 0; x < w / 2; x++) {
                        d[2 * x] = u[x];
                        d[2 * x + 1] = v[x];
                    }
                else
                    for (int x = 0; x < w / 2; x++) {
                        ((uint16_t *)d)[2 * x] = ((const uint16_t *)u)[x];
                        ((uint16_t *)d)[2 * x + 1] = ((const uint16_t *)v)[x];
                    }
            }
            Picture p;
            p.y = buf_.data();
            p.uv = uv;
            p.pitch = pitch;
            p.w = w;
            p.h = h;
            p.bits = bits_;
            p.pts = pts_.pop(0);
            av_frame_unref(f_);
            out(p);
        }
    }

    AVCodecContext *ctx_ = nullptr;
    AVFrame *f_ = nullptr;
    int bits_ = 8;
    std::vector<uint8_t> buf_;
    PtsQueue pts_;
};

}  // namespace

std::unique_ptr<Decoder> Decoder::create(const AVCodecParameters *par, std::string &why) {
    if (!getenv("HIFLIX_FAKE_HW")) {
        why = "am PC kein Hardware-Dekoder";
        return nullptr;
    }
    if (!supported_format(par, why)) return nullptr;
    auto d = std::make_unique<FakeDecoder>();
    if (!d->init(par, why)) return nullptr;
    return d;
}

#endif

}  // namespace hwdec
