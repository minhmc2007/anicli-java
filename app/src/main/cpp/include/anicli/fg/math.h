#pragma once

#include <algorithm>
#include <cmath>

namespace anicli::fg {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;

    Vec2 operator+(const Vec2& other) const { return {x + other.x, y + other.y}; }
    Vec2 operator-(const Vec2& other) const { return {x - other.x, y - other.y}; }
    Vec2 operator*(float scale) const { return {x * scale, y * scale}; }
    Vec2 operator/(float scale) const { return {x / scale, y / scale}; }
    float length() const { return std::sqrt(x * x + y * y); }
    float dot(const Vec2& other) const { return x * other.x + y * other.y; }
};

inline Vec2 clampFlow(Vec2 flow, float max_range) {
    if (max_range <= 0.0f) {
        return {0.0f, 0.0f};
    }
    const float len = flow.length();
    if (len > max_range) {
        const float scale = max_range / len;
        return {flow.x * scale, flow.y * scale};
    }
    return flow;
}

inline Vec2 warpPoint(Vec2 point, Vec2 flow, float t) {
    return {point.x + flow.x * t, point.y + flow.y * t};
}

inline Vec2 backwardWarpSamplePoint(Vec2 point, Vec2 forward_flow) {
    return {point.x + forward_flow.x, point.y + forward_flow.y};
}

inline float forwardBackwardError(Vec2 forward, Vec2 backward_sampled) {
    const Vec2 residual = forward + backward_sampled;
    return residual.length();
}

inline bool isFlowConsistent(Vec2 forward, Vec2 backward_sampled, float threshold) {
    return forwardBackwardError(forward, backward_sampled) <= threshold;
}

inline bool isOccluded(bool in_bounds, float fb_error, float fb_threshold) {
    return !in_bounds || fb_error > fb_threshold;
}

inline float computeConfidence(float sad, float sad_threshold, bool consistent) {
    const float denom = sad_threshold > 1e-6f ? sad_threshold : 1e-6f;
    const float match = std::clamp(1.0f - sad / denom, 0.0f, 1.0f);
    return consistent ? match : match * 0.25f;
}

inline float bilinearSampleValue(float x, float y, float width, float height) {
    const float max_x = width > 1.0f ? width - 1.0f : 0.0f;
    const float max_y = height > 1.0f ? height - 1.0f : 0.0f;
    return std::clamp(x, 0.0f, max_x) + std::clamp(y, 0.0f, max_y) * 0.5f;
}

inline float lumaFromRgb(float r, float g, float b) {
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

inline float edgeMagnitude(float l, float r, float u, float d) {
    return std::clamp(std::fabs(r - l) + std::fabs(d - u), 0.0f, 1.0f);
}

}  // namespace anicli::fg
