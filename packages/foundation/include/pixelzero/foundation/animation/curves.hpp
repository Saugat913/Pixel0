#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>

namespace pixelzero {

enum class CurveType : uint8_t {
    Linear = 0,
    EaseIn,
    EaseOut,
    EaseInOut,
    FastOutSlowIn,
    Decelerate,
    Bouncy,
    BounceOut,
    EaseOutBack,
    EaseOutExpo,
    Hyperbolic,
    Elastic,
    Custom
};

class Curve {
public:
    using CurveFn = std::function<float(float)>;

    Curve() : type_(CurveType::EaseOut) {}
    explicit Curve(CurveType type) : type_(type) {}
    explicit Curve(CurveFn custom_fn) : type_(CurveType::Custom), custom_fn_(std::move(custom_fn)) {}

    [[nodiscard]] float transform(float t) const {
        t = std::clamp(t, 0.0f, 1.0f);
        switch (type_) {
            case CurveType::Linear: return t;
            case CurveType::EaseIn: return t * t * t;
            case CurveType::EaseOut: {
                const float inv = 1.0f - t;
                return 1.0f - inv * inv * inv;
            }
            case CurveType::EaseInOut:
                return (t < 0.5f)
                    ? (4.0f * t * t * t)
                    : (1.0f - std::pow(-2.0f * t + 2.0f, 3.0f) * 0.5f);
            case CurveType::FastOutSlowIn:
                return evaluate_cubic_bezier(t, 0.4f, 0.0f, 0.2f, 1.0f);
            case CurveType::Decelerate: {
                const float inv = 1.0f - t;
                return 1.0f - inv * inv;
            }
            case CurveType::Bouncy:
            case CurveType::EaseOutBack: {
                constexpr float c1 = 1.70158f;
                constexpr float c3 = c1 + 1.0f;
                const float u = t - 1.0f;
                return 1.0f + c3 * u * u * u + c1 * u * u;
            }
            case CurveType::BounceOut: {
                constexpr float n1 = 7.5625f;
                constexpr float d1 = 2.75f;
                if (t < 1.0f / d1) {
                    return n1 * t * t;
                } else if (t < 2.0f / d1) {
                    float u = t - 1.5f / d1;
                    return n1 * u * u + 0.75f;
                } else if (t < 2.5f / d1) {
                    float u = t - 2.25f / d1;
                    return n1 * u * u + 0.9375f;
                } else {
                    float u = t - 2.625f / d1;
                    return n1 * u * u + 0.984375f;
                }
            }
            case CurveType::EaseOutExpo:
                return (t >= 1.0f) ? 1.0f : (1.0f - std::pow(2.0f, -10.0f * t));
            case CurveType::Hyperbolic: {
                // Smooth iOS hyperbolic damping curve: f(t) = (k*t) / (1 + (k-1)*t)
                constexpr float k = 3.2f;
                return (k * t) / (1.0f + (k - 1.0f) * t);
            }
            case CurveType::Elastic: {
                if (t <= 0.0f) return 0.0f;
                if (t >= 1.0f) return 1.0f;
                constexpr float c4 = (2.0f * 3.14159265f) / 3.0f;
                return std::pow(2.0f, -10.0f * t) * std::sin((t * 10.0f - 0.75f) * c4) + 1.0f;
            }
            case CurveType::Custom:
                return custom_fn_ ? custom_fn_(t) : t;
        }
        return t;
    }

    static float evaluate_cubic_bezier(float t, float /*x1*/, float y1, float /*x2*/, float y2) noexcept {
        const float u = 1.0f - t;
        return 3.0f * u * u * t * y1 + 3.0f * u * t * t * y2 + t * t * t;
    }

private:
    CurveType type_ = CurveType::EaseOut;
    CurveFn custom_fn_;
};

struct Curves {
    static Curve linear()          { return Curve(CurveType::Linear); }
    static Curve ease_in()         { return Curve(CurveType::EaseIn); }
    static Curve ease_out()        { return Curve(CurveType::EaseOut); }
    static Curve ease_in_out()     { return Curve(CurveType::EaseInOut); }
    static Curve fast_out_slow_in(){ return Curve(CurveType::FastOutSlowIn); }
    static Curve decelerate()      { return Curve(CurveType::Decelerate); }
    static Curve bouncy()          { return Curve(CurveType::Bouncy); }
    static Curve bounce_out()      { return Curve(CurveType::BounceOut); }
    static Curve ease_out_back()   { return Curve(CurveType::EaseOutBack); }
    static Curve ease_out_expo()   { return Curve(CurveType::EaseOutExpo); }
    static Curve hyperbolic()      { return Curve(CurveType::Hyperbolic); }
    static Curve elastic()         { return Curve(CurveType::Elastic); }
    static Curve cubic_bezier(float x1, float y1, float x2, float y2) {
        return Curve([x1, y1, x2, y2](float t) { return Curve::evaluate_cubic_bezier(t, x1, y1, x2, y2); });
    }
};

// Damped spring simulation for iOS 26/27 liquid pill morphing & press-scale bounce
struct SpringSimulation {
    float value = 0.0f;
    float target = 0.0f;
    float velocity = 0.0f;
    float stiffness = 420.0f;
    float damping = 30.0f;

    bool step(float dt_sec) noexcept {
        dt_sec = std::clamp(dt_sec, 0.001f, 0.05f);
        float force = -stiffness * (value - target);
        float damp = -damping * velocity;
        velocity += (force + damp) * dt_sec;
        value += velocity * dt_sec;
        if (std::abs(value - target) < 0.001f && std::abs(velocity) < 0.001f) {
            value = target;
            velocity = 0.0f;
            return false; // settled
        }
        return true; // still animating
    }

    [[nodiscard]] bool is_active() const noexcept {
        return std::abs(value - target) >= 0.001f || std::abs(velocity) >= 0.001f;
    }
};

} // namespace pixelzero
