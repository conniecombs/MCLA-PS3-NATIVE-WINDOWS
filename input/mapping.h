#pragma once
#include "pad_api.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace mcla::input {

// Bit positions in the two PS3 digital report bytes.
enum Action : unsigned {
    Select, L3, R3, Start, Up, Right, Down, Left, L2, R2, L1, R1,
    Triangle, Circle, Cross, Square, LLeft, LRight, LUp, LDown, RLeft, RRight,
    RUp, RDown, Count
};
constexpr uint16_t bit(Action button) { return uint16_t(1u << button); }

struct Axes {
    float x = 0, y = 0;  // positive Y is down
};
struct Device {
    uint16_t buttons = 0;
    Axes left, right;
    float l2 = 0, r2 = 0;
};
using Keyboard = std::array<bool, Count>;
enum class Camera { off, look, stick };

struct Tuning {
    float steering_deadzone = 0.14f;
    float camera_deadzone = 0.14f;
    float trigger_deadzone = 0.08f;
    float sensitivity = 1.0f;
    float smoothing_ms = 45.0f;
    bool invert_y = false;
    bool drive_with_triggers = false;
    Camera camera = Camera::look;
};

inline float axis(int value) {
    return value / (value < 0 ? 32768.0f : 32767.0f);
}
inline uint8_t stick(float value) {
    return uint8_t(std::lround(128 + std::clamp(value, -1.0f, 1.0f) *
        (value < 0 ? 128.0f : 127.0f)));
}
inline uint8_t pressure(float value) {
    return uint8_t(std::lround(std::clamp(value, 0.0f, 1.0f) * 255));
}
inline float remove_deadzone(float value, float deadzone) {
    return std::clamp((value - deadzone) / (1.0f - deadzone), 0.0f, 1.0f);
}
inline Axes stick_deadzone(Axes v, float deadzone) {
    float length = std::hypot(v.x, v.y);
    if (length <= deadzone) return {};
    // Preserve diagonals of square-gated devices. A round gate still reaches
    // the edge of the unit circle without clipping short diagonal movements.
    float scale = length > 1 ? 1 : remove_deadzone(length, deadzone) / length;
    return {v.x * scale, v.y * scale};
}

struct Mouse {
    Axes rate;
    uint64_t last = 0;
    void update(uint64_t now_ms, int dx, int dy, const Tuning& t) {
        if (!last || now_ms - last > 250) {
            rate = {};
            last = now_ms > 16 ? now_ms - 16 : 0;
        }
        float dt = float(std::max<uint64_t>(1, now_ms - last));
        last = now_ms;
        float blend = t.smoothing_ms > 0 ? -std::expm1(-dt / t.smoothing_ms) : 1;
        // Saturate after integrating the raw counts. This avoids losing the
        // short bursts from high-polling-rate mice. 1 count/ms is full scale.
        auto step = [&](float previous, int counts) {
            float target = float(counts) * t.sensitivity / dt;
            float value = previous + blend * (target - previous);
            return std::abs(value) < 0.005f ? 0.0f : std::clamp(value, -1.0f, 1.0f);
        };
        rate.x = step(rate.x, dx);
        rate.y = step(rate.y, t.invert_y ? -dy : dy);
    }
};

inline MclaPad compose(Device pad, const Keyboard& key, Axes look, const Tuning& t) {
    pad.left = stick_deadzone(pad.left, t.steering_deadzone);
    pad.right = stick_deadzone(pad.right, t.camera_deadzone);
    pad.l2 = remove_deadzone(pad.l2, t.trigger_deadzone);
    pad.r2 = remove_deadzone(pad.r2, t.trigger_deadzone);
    if (t.drive_with_triggers) {
        // The PS3 defaults use right-stick Y for the pedals and L2/R2 for
        // looking sideways. Swap those physical controls on request.
        float pedal = pad.l2 - pad.r2;
        pad.l2 = std::max(0.0f, -pad.right.x);
        pad.r2 = std::max(0.0f,  pad.right.x);
        pad.right = {0, pedal};
    }
    if (t.camera == Camera::look) {
        if (look.y > .45f) pad.l2 = pad.r2 = 1.0f;
        else if (look.x < -.16f) pad.l2 = 1;
        else if (look.x > .16f) pad.r2 = 1;
    } else if (t.camera == Camera::stick) {
        if (std::abs(look.x) > std::abs(pad.right.x)) pad.right.x = look.x;
        if (std::abs(look.y) > std::abs(pad.right.y)) pad.right.y = look.y;
    }
    auto pair = [&](float base, Action neg, Action pos) {
        return (key[neg] || key[pos]) ? float(int(key[pos]) - int(key[neg])) : base;
    };
    pad.left.x = pair(pad.left.x, LLeft, LRight);
    pad.left.y = pair(pad.left.y, LUp, LDown);
    pad.right.x = pair(pad.right.x, RLeft, RRight);
    pad.right.y = pair(pad.right.y, RUp, RDown);
    for (unsigned b = 0; b < 16; ++b)
        if (key[b]) pad.buttons |= uint16_t(1u << b);
    if (key[L2]) pad.l2 = 1;
    if (key[R2]) pad.r2 = 1;
    uint8_t l = pressure(pad.l2), r = pressure(pad.r2);
    if (l) pad.buttons |= bit(L2);
    if (r) pad.buttons |= bit(R2);
    return {pad.buttons, stick(pad.left.x), stick(pad.left.y),
        stick(pad.right.x), stick(pad.right.y), l, r, 1};
}

} // namespace mcla::input
