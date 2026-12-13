// Bilder dekodieren (JPEG/PNG über stb_image), optional verkleinern.
// Dekodieren läuft in Arbeitsthreads, das Hochladen als Textur im Hauptthread.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace image {

struct Pixels {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    bool ok() const { return w > 0 && h > 0; }
};

// max_w/max_h = 0: Originalgröße. Seitenverhältnis bleibt erhalten.
Pixels decode(const std::string &bytes, int max_w = 0, int max_h = 0);
Pixels load_file(const std::string &path, int max_w = 0, int max_h = 0);

}  // namespace image
