// Hardware-Videodekodierung (H.264 und HEVC).
//
// PS4: libSceVideodec2 (der Dekoder-Block der APU). Er nimmt Annex-B-Zugriffs-
// einheiten und liefert Bilder als halbplanares YUV 4:2:0 (Y-Ebene, dann UV
// verschränkt; 10 Bit als 16-Bit-Werte, rechtsbündig).
//
// PC: kein Hardware-Dekoder. Mit HIFLIX_FAKE_HW=1 gibt es einen Ersatz, der in
// FFmpeg dekodiert und dasselbe Ausgabeformat liefert. So lassen sich Annex-B-
// Umwandlung, Zeitstempel, Spulen und Farbumrechnung am PC prüfen.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct AVCodecParameters;

namespace hwdec {

struct Picture {
    const uint8_t *y = nullptr;   // w x h Werte
    const uint8_t *uv = nullptr;  // w/2 x h/2 Paare (U, V)
    int pitch = 0;                // Bytes je Zeile, für beide Ebenen
    int w = 0, h = 0;
    int bits = 8;                 // 8 oder 10 (dann 16 Bit je Wert)
    int64_t pts = 0;              // Zeitstempel aus der Eingabe (Anzeigereihenfolge)
};

using Output = std::function<void(const Picture &)>;

class Decoder {
public:
    // nullptr, wenn der Codec oder die Größe nicht passt oder kein Dekoder da ist.
    // why: Grund für das Log.
    static std::unique_ptr<Decoder> create(const AVCodecParameters *par, std::string &why);
    virtual ~Decoder() = default;

    // Eine Zugriffseinheit (Annex B) dekodieren. out wird für jedes fertige
    // Bild aufgerufen (kann 0- oder 1-mal sein). false = Dekoderfehler.
    virtual bool decode(const uint8_t *au, size_t n, int64_t pts, const Output &out) = 0;
    // Ende des Datenstroms: restliche Bilder ausgeben.
    virtual void drain(const Output &out) = 0;
    // Nach dem Spulen: alles verwerfen, ab dem nächsten Schlüsselbild neu.
    virtual void reset() = 0;
    virtual const char *name() const = 0;
};

}  // namespace hwdec
