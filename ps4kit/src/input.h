// Tasten-Flanken mit Wiederholung beim Gedrückthalten (wie im PS4-Menü)
// und kleine Animationshelfer.
#pragma once

#include "pk.h"

#include <cmath>
#include <cstdint>

namespace pk {

class Input {
public:
    // Einmal pro Frame aufrufen.
    void update(uint32_t held, double now) {
        pressed_ = held & ~held_;
        repeat_ = pressed_;
        for (int i = 0; i < 32; i++) {
            uint32_t bit = 1u << i;
            if (!(held & bit)) continue;
            if (pressed_ & bit) {
                next_[i] = now + 0.38;  // erste Wiederholung
            } else if (now >= next_[i] && (bit & (BTN_UP | BTN_DOWN | BTN_LEFT | BTN_RIGHT | BTN_L1 | BTN_R1))) {
                repeat_ |= bit;
                next_[i] = now + 0.075;
            }
        }
        held_ = held;
    }
    bool pressed(uint32_t b) const { return (pressed_ & b) != 0; }  // nur Flanke
    bool repeat(uint32_t b) const { return (repeat_ & b) != 0; }    // Flanke + Wiederholung
    bool held(uint32_t b) const { return (held_ & b) != 0; }
    uint32_t any_pressed() const { return pressed_; }
    // Alle Tasten als "schon gedrückt" markieren (nach Dialogen).
    void swallow() { pressed_ = repeat_ = 0; }

private:
    uint32_t held_ = 0, pressed_ = 0, repeat_ = 0;
    double next_[32] = {};
};

// Weiches Annähern an ein Ziel (bildratenunabhängig).
inline float approach(float cur, float target, float dt, float speed = 14.0f) {
    float k = 1.0f - std::exp(-speed * dt);
    float v = cur + (target - cur) * k;
    return std::fabs(v - target) < 0.001f ? target : v;
}

inline float ease_out(float t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return 1 - (1 - t) * (1 - t) * (1 - t);
}

}  // namespace pk
