#include "image.h"

#include "pk.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "../third_party/stb_image.h"

#include <algorithm>
#include <cstring>

namespace image {

namespace {

// Flächenmittelung - schnell genug und ohne Treppen beim Verkleinern.
Pixels box_downscale(const uint8_t *src, int sw, int sh, int dw, int dh) {
    Pixels out;
    out.w = dw;
    out.h = dh;
    out.rgba.resize((size_t)dw * dh * 4);
    for (int y = 0; y < dh; y++) {
        int y0 = y * sh / dh, y1 = std::max(y0 + 1, (y + 1) * sh / dh);
        for (int x = 0; x < dw; x++) {
            int x0 = x * sw / dw, x1 = std::max(x0 + 1, (x + 1) * sw / dw);
            uint32_t acc[4] = {0, 0, 0, 0};
            for (int yy = y0; yy < y1; yy++) {
                const uint8_t *p = src + ((size_t)yy * sw + x0) * 4;
                for (int xx = x0; xx < x1; xx++, p += 4) {
                    acc[0] += p[0];
                    acc[1] += p[1];
                    acc[2] += p[2];
                    acc[3] += p[3];
                }
            }
            uint32_t n = (uint32_t)((y1 - y0) * (x1 - x0));
            uint8_t *d = &out.rgba[((size_t)y * dw + x) * 4];
            for (int k = 0; k < 4; k++) d[k] = (uint8_t)(acc[k] / n);
        }
    }
    return out;
}

}  // namespace

Pixels decode(const std::string &bytes, int max_w, int max_h) {
    Pixels out;
    int w, h, n;
    uint8_t *px = stbi_load_from_memory((const stbi_uc *)bytes.data(), (int)bytes.size(), &w, &h, &n, 4);
    if (!px) return out;
    int dw = w, dh = h;
    if (max_w > 0 && dw > max_w) {
        dh = std::max(1, dh * max_w / dw);
        dw = max_w;
    }
    if (max_h > 0 && dh > max_h) {
        dw = std::max(1, dw * max_h / dh);
        dh = max_h;
    }
    if (dw != w || dh != h) {
        out = box_downscale(px, w, h, dw, dh);
    } else {
        out.w = w;
        out.h = h;
        out.rgba.assign(px, px + (size_t)w * h * 4);
    }
    stbi_image_free(px);
    return out;
}

Pixels load_file(const std::string &path, int max_w, int max_h) {
    std::string bytes;
    if (!pk::read_file(path, bytes)) return Pixels{};
    return decode(bytes, max_w, max_h);
}

}  // namespace image
