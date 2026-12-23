// Decisions that need neither the game nor ViceHook, so they can be tested on their own.
#pragma once

#include <cmath>
#include <cstdint>

namespace logic {

struct Vec2 { float x, y; };

// Where `point` is seen from `from` facing the unit vector `forward`: metres ahead and metres to the right.
inline void Relative(Vec2 from, Vec2 forward, Vec2 point, float& ahead, float& right)
{
    const float dx = point.x - from.x, dy = point.y - from.y;
    ahead = dx * forward.x + dy * forward.y;
    right = dx * forward.y - dy * forward.x;
}

// ---- Driver personalities ------------------------------------------------------------------------------------------

enum class Personality { Calm, Normal, Aggressive };

struct Style {
    float speed;       // times the speed the road allows
    float reaction;    // seconds before they answer
    float signalTime;  // seconds of indicator before they move
    float nerve;       // SET_DRIVER_AGGRESSIVENESS
    float ability;     // SET_DRIVER_ABILITY
};

inline Style StyleOf(Personality p)
{
    switch (p) {
    case Personality::Calm: return {0.90f, 0.5f, 1.5f, 0.0f, 1.0f};
    case Personality::Aggressive: return {1.15f, 1.5f, 0.6f, 1.0f, 0.8f};
    default: return {1.00f, 1.0f, 1.0f, 0.4f, 0.9f};
    }
}

// The same car always gets the same number.
inline uint32_t Roll(uint64_t a, uint64_t b, uint64_t salt)
{
    uint64_t h = a ^ (b * 0x9E3779B97F4A7C15ull) ^ salt;
    h ^= h >> 30;
    h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27;
    h *= 0x94D049BB133111EBull;
    h ^= h >> 31;
    return static_cast<uint32_t>(h % 100);
}

inline Personality PersonalityOf(uint64_t a, uint64_t b, int calmPercent, int aggressivePercent)
{
    const int roll = static_cast<int>(Roll(a, b, 1));
    if (roll < aggressivePercent)
        return Personality::Aggressive;
    return roll < aggressivePercent + calmPercent ? Personality::Calm : Personality::Normal;
}

// ---- Weather and night ---------------------------------------------------------------------------------------------

// rain, snow, fog: 0..1. Returns the factor careful drivers put on their speed.
inline float CautionFactor(float rain, float snow, float fog, int hour)
{
    auto unit = [](float v) { return v < 0 ? 0.0f : v > 1 ? 1.0f : v; };
    float f = 1.0f - 0.20f * unit(rain) - 0.30f * unit(snow) - 0.20f * unit(fog);
    if (hour >= 20 || hour < 6)
        f -= 0.08f;
    return f < 0.6f ? 0.6f : f;
}

// ---- Crashes -------------------------------------------------------------------------------------------------------

// Hard braking is about 1 g. Losing speed at twice that, and more than a little of it, is a hit.
inline bool IsCrash(float speedBefore, float speedNow, float seconds)
{
    const float lost = speedBefore - speedNow;
    return seconds > 0.0f && seconds < 0.5f && lost > 2.5f && lost / seconds > 20.0f;
}

// ---- Route speeds --------------------------------------------------------------------------------------------------

constexpr int kMaxPoints = 35;

// What was last written to a route, by road node, so a factor is always put on the game's own speed and never twice.
struct SpeedMemory {
    struct Point { uint32_t node; float original, written; };
    Point point[kMaxPoints];
    int count = 0;
};

// Scales the speeds (m/s) of a route in place. A factor of 1 puts the game's own speeds back.
inline void ScaleSpeeds(const uint32_t* node, float* speed, int n, float factor, SpeedMemory& memory)
{
    if (n > kMaxPoints)
        n = kMaxPoints;
    float original[kMaxPoints];
    for (int i = 0; i < n; i++) {
        original[i] = speed[i];
        for (int j = 0; j < memory.count; j++)
            if (memory.point[j].node == node[i] && std::fabs(memory.point[j].written - speed[i]) < 1e-3f)
                original[i] = memory.point[j].original;
    }
    SpeedMemory next;
    for (int i = 0; i < n; i++) {
        const float base = original[i];
        if (!(base > 1.0f && base < 70.0f)) // points without a speed of their own hold a huge number
            continue;
        float f = factor;
        if (factor > 1.0f) { // a point slower than the road around it is a bend: no extra speed there
            float top = base;
            for (int j = i > 4 ? i - 4 : 0; j < n && j <= i + 4; j++)
                if (original[j] < 70.0f && original[j] > top)
                    top = original[j];
            const float straight = (base / top - 0.6f) / 0.35f;
            f = 1.0f + (factor - 1.0f) * (straight < 0 ? 0 : straight > 1 ? 1 : straight);
        }
        float to = base * f;
        if (factor > 1.0f && to > 54.0f)
            to = base > 54.0f ? base : 54.0f;
        speed[i] = to;
        if (std::fabs(to - base) > 1e-3f)
            next.point[next.count++] = {node[i], base, to};
    }
    memory = next;
}

} // namespace logic
