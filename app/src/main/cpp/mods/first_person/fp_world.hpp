#pragma once

#include <api/types.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace sense::fp {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr float kNearPlane = 0.25f;

// World scale calibrated directly to the original 1920x1080 layers (png_02, png_03, png_14).
constexpr float kWorldScale = 0.1f;        // 1 world meter = 10 game Y pixels
constexpr float kSummitZ = 2500.0f;        // FINAL_START (25000 px)
constexpr float kLayerWidthM = 36.0f;      // Full 1920px original layer width in world meters
constexpr float kLayerTileLenM = 20.25f;   // 1080px height in world meters (exact 16:9 aspect)
constexpr float kRoadHalfWidthM = 2.05f;   // Matches original png_14 road width on 1920px frame
constexpr float kRoadTileLenM = 4.10f;     // Exact square aspect for 160x160 road texture
constexpr float kMeadowInnerM = 2.25f;     // Inner edge where flora/stones begin
constexpr float kMeadowOuterM = 9.30f;     // Flora limit safely inside the cliff rim
constexpr float kCliffBaseHalfW = 9.80f;   // Matches png_03 brown meadow edge (u=0.228..0.772)
constexpr float kSeaDropM = 5.40f;         // Sea elevation below the mountain plateau (y = -5.4m)
constexpr float kCliffBatOffM = 16.50f;    // Wide sweeping coastal slope down to the sandy beach
constexpr float kSandWidthM = 4.20f;       // Gentle golden sand shoreline meeting the turquoise surf
constexpr float kBoulderRadius = 1.05f;
constexpr float kBaseSlopeGrade = 0.20f;

inline float smoothstep(float e0, float e1, float x) {
    float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Gentle continuous uphill mountain elevation rising above the fixed ocean level (y = -kSeaDropM).
inline float plateauY(float z) {
    if (z <= 0.0f) return 0.0f;
    float zEff = z - 6.0f * (1.0f - std::exp(-z / 6.0f));
    return zEff * 0.072f + 0.55f * std::sin(z * 0.045f) * smoothstep(0.0f, 35.0f, z);
}

inline float plateauSlope(float z) {
    if (z <= 0.0f) return 0.0f;
    return 0.072f * (1.0f - std::exp(-z / 6.0f))
         + 0.02475f * std::cos(z * 0.045f) * smoothstep(0.0f, 35.0f, z);
}

// Subtle organic headland curvature matching png_03's natural wavy cliff coastline.
inline float cliffEdgeOffset(float z, int side) {
    float ph = (side < 0) ? 1.7f : 0.0f;
    return 0.78f * std::sin(z * 0.145f + ph) + 0.44f * std::cos(z * 0.285f + 0.8f - ph * 0.6f);
}

inline float cliffTopX(float z, int side) {
    float w = kCliffBaseHalfW + cliffEdgeOffset(z, side);
    return (side < 0) ? -w : w;
}

inline float cliffBotX(float z, int side) {
    float drop = std::max(0.0f, plateauY(z)) + kSeaDropM;
    float batter = std::min(34.0f, kCliffBatOffM + std::max(0.0f, drop - kSeaDropM) * 1.15f);
    float w = kCliffBaseHalfW + batter + cliffEdgeOffset(z, side) * 1.12f;
    return (side < 0) ? -w : w;
}

// Shared exact mountain surface height (plateau -> smooth 8-tier S-curve coastal slope -> sea level).
inline float terrainY(float x, float z) {
    float py = plateauY(z);
    int side = (x < 0.0f) ? -1 : 1;
    float ax = std::abs(x);
    float topW = std::abs(cliffTopX(z, side));
    if (ax <= topW) return py;
    float botW = std::abs(cliffBotX(z, side));
    if (ax >= botW) return -kSeaDropM;
    float f = (ax - topW) / std::max(0.01f, botW - topW);
    float s = f * f * (3.0f - 2.0f * f);
    return py + (-kSeaDropM - py) * s;
}

// Lateral derivative d(terrainY)/dx used for real gravity-driven rolling down the coastal hillside.
inline float terrainSlopeX(float x, float z) {
    int side = (x < 0.0f) ? -1 : 1;
    float ax = std::abs(x);
    float topW = std::abs(cliffTopX(z, side));
    float botW = std::abs(cliffBotX(z, side));
    if (ax <= topW || ax >= botW) return 0.0f;
    float span = std::max(0.01f, botW - topW);
    float f = (ax - topW) / span;
    float dsdf = 6.0f * f * (1.0f - f);
    float drop = std::max(0.0f, plateauY(z)) + kSeaDropM;
    return -static_cast<float>(side) * (drop * dsdf / span);
}

struct Vec3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    Vec3f() = default;
    Vec3f(float _x, float _y, float _z) : x(_x), y(_y), z(_z) {}

    Vec3f operator+(const Vec3f& o) const { return { x + o.x, y + o.y, z + o.z }; }
    Vec3f operator-(const Vec3f& o) const { return { x - o.x, y - o.y, z - o.z }; }
    Vec3f operator*(float s) const { return { x * s, y * s, z * s }; }
    Vec3f operator/(float s) const { return (s != 0.0f) ? Vec3f{ x / s, y / s, z / s } : Vec3f{}; }

    Vec3f& operator+=(const Vec3f& o) { x += o.x; y += o.y; z += o.z; return *this; }

    float lengthSq() const { return x * x + y * y + z * z; }
    float length() const { return std::sqrt(lengthSq()); }

    Vec3f normalized() const {
        float l = length();
        return (l > 1e-5f) ? (*this / l) : Vec3f{};
    }

    static float dot(const Vec3f& a, const Vec3f& b) {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    static Vec3f cross(const Vec3f& a, const Vec3f& b) {
        return {
            a.y * b.z - a.z * b.y,
            a.z * b.x - a.x * b.z,
            a.x * b.y - a.y * b.x
        };
    }
};

struct ColorF {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    ColorF() = default;
    ColorF(float _r, float _g, float _b, float _a = 1.0f) : r(_r), g(_g), b(_b), a(_a) {}

    static ColorF fromByte(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        return { r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f };
    }

    static ColorF lerp(const ColorF& c0, const ColorF& c1, float t) {
        float k = std::clamp(t, 0.0f, 1.0f);
        return {
            c0.r + (c1.r - c0.r) * k,
            c0.g + (c1.g - c0.g) * k,
            c0.b + (c1.b - c0.b) * k,
            c0.a + (c1.a - c0.a) * k
        };
    }

    Color toColor() const {
        return Color(
            static_cast<uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f),
            static_cast<uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f),
            static_cast<uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f),
            static_cast<uint8_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f)
        );
    }

    SDL_Color toSDL() const {
        Color c = toColor();
        return { c.r, c.g, c.b, c.a };
    }
};

struct ClipVertex {
    Vec3f cam;
    float u = 0.0f;
    float v = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    static ClipVertex lerp(const ClipVertex& p0, const ClipVertex& p1, float t) {
        ClipVertex out;
        out.cam = p0.cam + (p1.cam - p0.cam) * t;
        out.u = p0.u + (p1.u - p0.u) * t;
        out.v = p0.v + (p1.v - p0.v) * t;
        out.r = p0.r + (p1.r - p0.r) * t;
        out.g = p0.g + (p1.g - p0.g) * t;
        out.b = p0.b + (p1.b - p0.b) * t;
        out.a = p0.a + (p1.a - p0.a) * t;
        return out;
    }
};

inline int clipPolyNear(const ClipVertex* inVerts, int inCount, ClipVertex* outVerts, float nearZ = kNearPlane) {
    int outCount = 0;
    if (inCount < 3) return 0;

    ClipVertex prev = inVerts[inCount - 1];
    bool prevInside = (prev.cam.z >= nearZ);

    for (int i = 0; i < inCount; ++i) {
        ClipVertex cur = inVerts[i];
        bool curInside = (cur.cam.z >= nearZ);

        if (curInside != prevInside) {
            float denom = cur.cam.z - prev.cam.z;
            float t = (std::abs(denom) > 1e-6f) ? ((nearZ - prev.cam.z) / denom) : 0.0f;
            ClipVertex clipped = ClipVertex::lerp(prev, cur, std::clamp(t, 0.0f, 1.0f));
            clipped.cam.z = nearZ;
            outVerts[outCount++] = clipped;
        }
        if (curInside) {
            outVerts[outCount++] = cur;
        }
        prev = cur;
        prevInside = curInside;
    }
    return outCount;
}

inline float hash2D(int x, int z, int seed = 0) {
    uint32_t h = static_cast<uint32_t>(x) * 374761393u
               ^ static_cast<uint32_t>(z) * 668265263u
               ^ static_cast<uint32_t>(seed) * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h = h ^ (h >> 16);
    return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
}

inline float wrapAngle(float a) {
    while (a > kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

// Original SENSE: The Game checkpoints and philosophical lines (verbatim from executable).
struct CheckpointInfo {
    int gameY;
    float worldZ;
    const char* label;
    const char* quote;
};

inline const std::vector<CheckpointInfo>& getCheckpoints() {
    static const std::vector<CheckpointInfo> kCheckpoints = {
        {     0,    0.0f, "IDLE",  "You opened your eyes, but did you see anything new?" },
        {   500,   50.0f, "I",     "Every day is like the one before, yet you search for differences" },
        {  1500,  150.0f, "II",    "People chase dreams, but who said dreams hold value?" },
        {  2500,  250.0f, "III",   "How many questions have you asked, and how many answers have you received?" },
        {  3500,  350.0f, "IV",    "The world moves in circles, but where is its beginning and where is its end?" },
        {  4500,  450.0f, "V",     "You strive to find a purpose, but what is it even for?" },
        {  5500,  550.0f, "VI",    "Stones lie on the ground for millennia, yet you live for only a moment." },
        {  6500,  650.0f, "VII",   "What matters more: your thoughts or the sound of the wind?" },
        {  7500,  750.0f, "VIII",  "The history of the world is full of heroes, but no one remembers them." },
        {  8500,  850.0f, "IX",    "If something disappears tomorrow, what changes today?" },
        {  9500,  950.0f, "X",     "The sun rises every day, but not for you." },
        { 10500, 1050.0f, "XI",    "Your heart beats, but who cares?" },
        { 11500, 1150.0f, "XII",   "Everything you build will one day turn to dust." },
        { 12500, 1250.0f, "XIII",  "You search for truth, but in this world, there is no law of truth." },
        { 13500, 1350.0f, "XIV",   "You search for gods, but there are none." },
        { 14500, 1450.0f, "XV",    "Joy and pain alternate, but both eventually fade." },
        { 15500, 1550.0f, "XVI",   "You want to be needed, but by whom?" },
        { 16500, 1650.0f, "XVII",  "The stars shine, but not to show you the way." },
        { 17500, 1750.0f, "XVIII", "Eternity is a word that both frightens and frees." },
        { 18500, 1850.0f, "XIX",   "In this chaos, you seek meaning, but chaos demands no explanation." },
        { 19500, 1950.0f, "XX",    "THE UNIVERSE DOESN'T MAKE SENSE." },
        { 25000, 2500.0f, "FINAL", "THE UNIVERSE DOESN'T MAKE SENSE." }
    };
    return kCheckpoints;
}

// Logical slope steepness used strictly for physical boulder resistance & rollback
// (safe flat landings around every original checkpoint).
inline float slopeSteepness(float z, bool endlessMode) {
    if (z < 2.0f) return 0.35f;
    if (!endlessMode && z >= kSummitZ - 6.0f) return 0.0f;

    if (z >= 42.0f && z <= 1958.0f) {
        float mod = std::fmod(z - 50.0f, 100.0f);
        if (mod > 50.0f) mod -= 100.0f;
        if (mod < -50.0f) mod += 100.0f;
        if (std::abs(mod) < 6.0f) {
            return 0.10f * smoothstep(2.0f, 6.0f, std::abs(mod));
        }
    }

    float wave = 0.85f + 0.38f * std::sin(z * 0.038f);
    return std::clamp(wave, 0.40f, 1.40f);
}

inline float slopeDZ(float z, bool endlessMode) {
    return kBaseSlopeGrade * slopeSteepness(z, endlessMode);
}

} // namespace sense::fp
