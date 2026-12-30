#include "fp_renderer.hpp"
#include <api/render.hpp>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <vector>

namespace sense::fp {

namespace {

inline void fillRect2D(SDL_Renderer* renderer, int x, int y, int w, int h, const Color& c) {
    if (w <= 0 || h <= 0) return;
    auto& f = sdl();
    if (!f.setRenderDrawColor || !f.renderFillRect) return;
    if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
    f.setRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
    SDL_Rect r{ x, y, w, h };
    f.renderFillRect(renderer, &r);
}

inline void drawTex(SDL_Renderer* renderer, SDL_Texture* tex,
                    const SDL_Rect* src, const SDL_Rect* dst,
                    uint8_t r = 255, uint8_t g = 255, uint8_t b = 255, uint8_t a = 255) {
    if (!tex || !dst || dst->w <= 0 || dst->h <= 0) return;
    auto& f = sdl();
    if (!f.renderCopy) return;
    if (f.setTextureColorMod) f.setTextureColorMod(tex, r, g, b);
    if (f.setTextureAlphaMod) f.setTextureAlphaMod(tex, a);
    f.renderCopy(renderer, tex, src, dst);
    if (f.setTextureColorMod) f.setTextureColorMod(tex, 255, 255, 255);
    if (f.setTextureAlphaMod) f.setTextureAlphaMod(tex, 255);
}

inline float mirrorCoord01(float z, float period) {
    float cellF = z / period;
    int cell = static_cast<int>(std::floor(cellF));
    float frac = cellF - static_cast<float>(cell);
    return ((cell & 1) != 0) ? (1.0f - frac) : frac;
}

inline std::pair<float, float> mirrorSegV(float z0, float z1, float period) {
    float mid = 0.5f * (z0 + z1);
    int cell = static_cast<int>(std::floor(mid / period));
    bool flip = ((cell & 1) != 0);
    float f0 = std::clamp((z0 / period) - static_cast<float>(cell), 0.0f, 1.0f);
    float f1 = std::clamp((z1 / period) - static_cast<float>(cell), 0.0f, 1.0f);
    float v0 = std::clamp(flip ? (1.0f - f0) : f0, 0.001f, 0.999f);
    float v1 = std::clamp(flip ? (1.0f - f1) : f1, 0.001f, 0.999f);
    return { v0, v1 };
}

inline std::vector<std::string> wrapTextLines(const std::string& text, float scale, int maxWidthPx) {
    auto& rc = sense::RenderController::instance();
    std::vector<std::string> lines;
    if (text.empty()) return lines;
    std::istringstream iss(text);
    std::string word, current;
    while (iss >> word) {
        std::string candidate = current.empty() ? word : (current + " " + word);
        if (!current.empty() && rc.getTextSize(candidate, scale).x > maxWidthPx) {
            lines.push_back(current);
            current = word;
        } else {
            current = candidate;
        }
    }
    if (!current.empty()) lines.push_back(current);
    return lines;
}

struct Proj2D {
    float sx = 0.0f;
    float sy = 0.0f;
    float scale = 0.0f;
    float depth = 0.0f;
};

inline bool projectWorld3D(float wx, float wy, float wz, const FPState& st,
                           float horizonY, float focal, int screenW, Proj2D& out) {
    float dx = wx - st.camPos.x;
    float dy = wy - st.camPos.y;
    float dz = wz - st.camPos.z;
    float sy = std::sin(st.yaw);
    float cy = std::cos(st.yaw);

    float forward = dx * sy + dz * cy;
    float side    = dx * cy - dz * sy;
    if (forward <= 0.35f) return false;

    float inv = focal / forward;
    out.sx = screenW * 0.5f + side * inv;
    out.sy = horizonY - dy * inv;
    out.scale = inv;
    out.depth = forward;
    return true;
}

inline Vec3f rotateBoulder(const Vec3f& v, float rollX, float rollZ) {
    float cx = std::cos(rollX), sx = std::sin(rollX);
    Vec3f r1 = { v.x, v.y * cx - v.z * sx, v.y * sx + v.z * cx };
    float cz = std::cos(rollZ), sz = std::sin(rollZ);
    return { r1.x * cz - r1.y * sz, r1.x * sz + r1.y * cz, r1.z };
}

struct WorldQuad {
    SDL_Texture* tex = nullptr;
    Vec3f p[4];
    float u[4]{};
    float v[4]{};
    ColorF c[4];
    float depth = 0.0f;
};

inline void emitClippedQuad(const WorldQuad& q, const FPState& state,
                            float horizonY, float focal, int screenW,
                            std::vector<SDL_Vertex>& verts, std::vector<int>& idxs) {
    const float sy = std::sin(state.yaw);
    const float cy = std::cos(state.yaw);
    Vec3f fwdFlat = { sy, 0.0f, cy };
    Vec3f right   = { cy, 0.0f, -sy };

    ClipVertex inV[4];
    bool any = false;
    for (int i = 0; i < 4; ++i) {
        Vec3f d = q.p[i] - state.camPos;
        inV[i].cam = { Vec3f::dot(d, right), d.y, Vec3f::dot(d, fwdFlat) };
        inV[i].u = q.u[i];
        inV[i].v = q.v[i];
        inV[i].r = q.c[i].r;
        inV[i].g = q.c[i].g;
        inV[i].b = q.c[i].b;
        inV[i].a = q.c[i].a;
        if (inV[i].cam.z >= kNearPlane) any = true;
    }
    if (!any) return;

    ClipVertex clipped[10];
    int cnt = clipPolyNear(inV, 4, clipped, kNearPlane);
    if (cnt < 3) return;

    int base = static_cast<int>(verts.size());
    for (int i = 0; i < cnt; ++i) {
        float invZ = 1.0f / std::max(kNearPlane, clipped[i].cam.z);
        SDL_Vertex sv;
        sv.position = {
            screenW * 0.5f + clipped[i].cam.x * invZ * focal,
            horizonY - clipped[i].cam.y * invZ * focal
        };
        sv.color = ColorF(clipped[i].r, clipped[i].g, clipped[i].b, clipped[i].a).toSDL();
        sv.tex_coord = { clipped[i].u, clipped[i].v };
        verts.push_back(sv);
    }
    for (int i = 1; i + 1 < cnt; ++i) {
        idxs.push_back(base);
        idxs.push_back(base + i);
        idxs.push_back(base + i + 1);
    }
}

struct FloraItem {
    float depth;
    float sx;
    float sy;
    float scale;
    SDL_Texture* tex;
    int w;
    int h;
    int kind;
    float sizeVar;
    float worldPhase;
    bool isBoulder = false;
};

} // namespace

void FPRenderer::render(SDL_Renderer* renderer, FPAssets& assets, const FPState& state, int screenW, int screenH) {
    if (!renderer || screenW <= 0 || screenH <= 0) return;
    assets.ensureLoaded(renderer);

    float fovRad = std::clamp(state.fovDeg, 45.0f, 115.0f) * kDegToRad;
    float focal = (screenH * 0.5f) / std::tan(fovRad * 0.5f);
    float horizonY = screenH * 0.43f + std::tan(std::clamp(state.pitch, -1.05f, 1.05f)) * (screenH * 0.48f);
    horizonY = std::clamp(horizonY, -screenH * 0.25f, screenH * 1.15f);

    // Storybook Disney golden-hour sun nestled in upper-left sky (frames peak, clouds, rays & ocean glitter)
    Vec3f sunDir = Vec3f(-0.62f, 0.27f, 0.74f).normalized();

    renderSky(renderer, state, horizonY, focal, sunDir, screenW, screenH);
    renderLowerSea(renderer, assets, state, horizonY, focal, screenW, screenH);
    renderDistantIslands(renderer, state, horizonY, focal, sunDir, screenW, screenH);
    renderSeaWildlife(renderer, state, horizonY, focal, sunDir, screenW, screenH);

    // True ray-vs-terrain occlusion (16 samples): if the mountain ridge blocks sight to the boulder
    // rolling down the far slope or sinking into the sea, draw it strictly behind the terrain.
    bool boulderOccluded = false;
    if (state.boulderOnSlope || state.boulderFalling) {
        for (int s = 1; s <= 16; ++s) {
            float t = static_cast<float>(s) / 17.0f;
            float sx = state.camPos.x + (state.boulderPos.x - state.camPos.x) * t;
            float sy = state.camPos.y + (state.boulderPos.y + state.boulderRadius * 0.25f - state.camPos.y) * t;
            float sz = state.camPos.z + (state.boulderPos.z - state.camPos.z) * t;
            if (terrainY(sx, sz) > sy + 0.08f) {
                boulderOccluded = true;
                break;
            }
        }
    }

    // Submerged portion (y <= -kSeaDropM) always renders BEHIND the cliff, beach, foam, meadow & flowers,
    // softly tinted into the turquoise water so the boulder visibly sinks INTO the ocean instead of on top of it!
    if (state.boulderFalling && !boulderOccluded) {
        renderBoulder3D(renderer, assets, state, horizonY, focal, sunDir, screenW, screenH, BoulderPass::Submerged);
    }

    // Occluded boulder rolling down/into the sea behind the ridge draws strictly behind the mountain.
    if ((state.boulderOnSlope || state.boulderFalling) && boulderOccluded) {
        renderBoulder3D(renderer, assets, state, horizonY, focal, sunDir, screenW, screenH,
                        state.boulderFalling ? BoulderPass::AboveWater : BoulderPass::Full);
    }

    renderPlateauAndCliffs(renderer, assets, state, horizonY, focal, sunDir, screenW, screenH);
    renderAnimals(renderer, assets, state, horizonY, focal, screenW, screenH, true);

    // Visible boulder on the hillside or sinking above the waterline renders AFTER the terrain slope,
    // but STRICTLY BEFORE meadow sprites & foreground animals so rim flowers/grass never get covered!
    if ((state.boulderOnSlope || state.boulderFalling) && !boulderOccluded) {
        renderBoulder3D(renderer, assets, state, horizonY, focal, sunDir, screenW, screenH,
                        state.boulderFalling ? BoulderPass::AboveWater : BoulderPass::Full);
    }

    renderSpritesAndBoulder(renderer, assets, state, horizonY, focal, sunDir, screenW, screenH);
    renderAnimals(renderer, assets, state, horizonY, focal, screenW, screenH, false);
    renderSeagulls(renderer, state, horizonY, focal, screenW, screenH);

    // Swirling sunlit golden pollen motes & pastel blossom petals carried by the sea breeze
    if (assets.softShadowTex) {
        const int moteCount = 48;
        for (int i = 0; i < moteCount; ++i) {
            float fx = hash2D(i, 17, 9001);
            float fy = hash2D(i, 31, 9013);
            float fz = hash2D(i, 53, 9029);
            float drift = (i % 3 == 0) ? 1.45f : 0.72f;
            float wx = (fx - 0.5f) * 20.0f + std::sin(state.timeSec * 0.58f + i * 1.7f) * 2.1f;
            float wz = state.camPos.z + std::fmod(fz * 32.0f - state.timeSec * drift + 640.0f, 32.0f) - 2.0f;
            float wy = plateauY(wz) + 0.40f + fy * 3.6f + std::sin(state.timeSec * 1.15f + i * 2.3f) * 0.36f;
            Proj2D mp;
            if (!projectWorld3D(wx, wy, wz, state, horizonY, focal, screenW, mp)) continue;
            if (mp.depth < 1.1f || mp.depth > 30.0f) continue;
            int sz = std::clamp(static_cast<int>(mp.scale * ((i % 3 == 0) ? 0.13f : 0.095f)), 2, 10);
            float fade = smoothstep(1.1f, 4.2f, mp.depth) * smoothstep(30.0f, 13.0f, mp.depth);
            float pulse = 0.48f + 0.52f * std::sin(state.timeSec * 2.3f + i * 3.1f);
            uint8_t a = static_cast<uint8_t>(std::clamp(fade * pulse * 195.0f, 0.0f, 205.0f));
            SDL_Rect md{ static_cast<int>(mp.sx) - sz / 2, static_cast<int>(mp.sy) - sz / 2, sz, sz };
            if (i % 3 == 0) {
                uint8_t pr = (i % 6 == 0) ? 255 : 255;
                uint8_t pg = (i % 6 == 0) ? 210 : 238;
                uint8_t pb = (i % 6 == 0) ? 228 : 196;
                drawTex(renderer, assets.softShadowTex, nullptr, &md, pr, pg, pb, a);
            } else {
                drawTex(renderer, assets.softShadowTex, nullptr, &md, 255, 232, 174, a);
            }
        }
    }

    ShaderParams sp;
    sp.timeSec = state.timeSec;
    sp.horizonNorm = std::clamp(horizonY / static_cast<float>(screenH), 0.0f, 1.0f);
    sp.camYaw = state.yaw;
    sp.camPitch = state.pitch;
    sp.camX = state.camPos.x;
    sp.camY = state.camPos.y;
    sp.camZ = state.camPos.z;
    sp.groundY = plateauY(state.camPos.z);
    sp.invFocalW = static_cast<float>(screenW) / std::max(1.0f, focal);
    sp.invFocalH = static_cast<float>(screenH) / std::max(1.0f, focal);
    sp.sunDirX = sunDir.x;
    sp.sunDirY = sunDir.y;
    sp.sunDirZ = sunDir.z;
    sp.seaDropM = kSeaDropM;
    m_shader.apply(renderer, screenW, screenH, sp);

    // Draw crisp UI/text strictly AFTER the GPU shader pass so typography stays razor-sharp
    renderHud(renderer, assets, state, screenW, screenH);
}

void FPRenderer::renderSky(SDL_Renderer* renderer, const FPState& /*state*/, float horizonY, float /*focal*/,
                           const Vec3f& /*sunDir*/, int screenW, int screenH) {
    int skyBottom = std::clamp(static_cast<int>(horizonY) + 4, 0, screenH);
    if (skyBottom <= 0) return;

    // Pure cerulean-to-aqua base gradient (clean chroma mask for GPU HLSL clouds & golden-hour sky dome)
    constexpr int kBands = 28;
    int bandH = std::max(1, (skyBottom + kBands - 1) / kBands);
    const ColorF zenith = ColorF::fromByte(88, 162, 212);
    const ColorF midSky = ColorF::fromByte(146, 206, 234);
    const ColorF horSky = ColorF::fromByte(210, 236, 244);

    for (int i = 0; i < kBands; ++i) {
        int y = i * bandH;
        if (y >= skyBottom) break;
        int h = std::min(bandH, skyBottom - y);
        float t = static_cast<float>(y) / std::max(1.0f, static_cast<float>(skyBottom));
        ColorF c = (t < 0.56f)
            ? ColorF::lerp(zenith, midSky, t / 0.56f)
            : ColorF::lerp(midSky, horSky, (t - 0.56f) / 0.44f);
        fillRect2D(renderer, 0, y, screenW, h, c.toColor());
    }
}

// Renders the ocean plane strictly BELOW the mountain plateau at y = -kSeaDropM,
// using the original png_02 watercolor texture + golden sand beach (png_03) + lapping foam.
void FPRenderer::renderLowerSea(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                                float horizonY, float focal, int screenW, int screenH) {
    auto& f = sdl();
    int startY = std::max(0, static_cast<int>(horizonY));
    if (startY >= screenH) return;

    const float relSeaEye = state.camPos.y + kSeaDropM;
    const ColorF deepSea = ColorF::fromByte(24, 144, 170);   // Deeper turquoise below cliff shadow
    const ColorF midSea  = ColorF::fromByte(36, 166, 190);   // Original png_02 watercolor tone
    const ColorF horMist = ColorF::fromByte(206, 231, 238);  // Matches sky horizon seamlessly

    const float syCam = std::sin(state.yaw);
    const float cyCam = std::cos(state.yaw);
    const float fogScale = std::max(1.0f, relSeaEye / 5.5f);
    const float fogNear = 48.0f * fogScale;
    const float fogFar  = 165.0f * fogScale;

    // 1. Sea plane filling below horizon using original png_02 watercolor strips (animated gentle drift)
    constexpr int kStripH = 2;
    const bool useGeom = (f.renderGeometry != nullptr && assets.waterTex != nullptr && relSeaEye > 0.25f);
    std::vector<SDL_Vertex> waterVerts;
    std::vector<int> waterIdx;
    if (useGeom) {
        waterVerts.reserve(2048);
        waterIdx.reserve(3072);
    }

    float waveDriftZ = state.timeSec * 0.48f;
    float waveDriftX = std::sin(state.timeSec * 0.55f) * 0.45f;

    for (int y = startY; y < screenH; y += kStripH) {
        int h = std::min(kStripH, screenH - y);
        float dy = static_cast<float>(y) - horizonY + 1.0f;
        float rowDist = (std::max(0.25f, relSeaEye) * focal) / dy;
        float fog = smoothstep(fogNear, fogFar, rowDist);
        float depthFade = smoothstep(12.0f, 125.0f, rowDist);
        ColorF baseSea = ColorF::lerp(ColorF::lerp(deepSea, midSea, depthFade), horMist, fog);
        fillRect2D(renderer, 0, y, screenW, h, baseSea.toColor());

        if (!useGeom || fog >= 0.96f) continue;

        float halfSide = screenW * 0.5f * (rowDist / focal);
        float wx0 = state.camPos.x + syCam * rowDist - cyCam * halfSide + waveDriftX;
        float wz0 = state.camPos.z + cyCam * rowDist + syCam * halfSide + waveDriftZ;
        float wx1 = state.camPos.x + syCam * rowDist + cyCam * halfSide + waveDriftX;
        float wz1 = state.camPos.z + cyCam * rowDist - syCam * halfSide + waveDriftZ;

        // Blend subtle original png_02 watercolor texture softly over base sea (zero harsh banding)
        float u0 = 0.012f + 0.072f * mirrorCoord01(wx0 * 0.045f, 1.0f);
        float u1 = 0.012f + 0.072f * mirrorCoord01(wx1 * 0.045f, 1.0f);
        float v0 = 0.08f + 0.84f * mirrorCoord01(wz0 * 0.55f, kLayerTileLenM);
        float v1 = 0.08f + 0.84f * mirrorCoord01(wz1 * 0.55f, kLayerTileLenM);
        if (std::abs(u1 - u0) > 0.055f) u1 = u0;

        uint8_t a = static_cast<uint8_t>(std::clamp((1.0f - fog) * 0.34f, 0.0f, 1.0f) * 255.0f);
        SDL_Color sc{ 232, 248, 252, a };
        int base = static_cast<int>(waterVerts.size());
        float yf0 = static_cast<float>(y);
        float yf1 = static_cast<float>(y + h);
        waterVerts.push_back({ { 0.0f, yf0 }, sc, { u0, v0 } });
        waterVerts.push_back({ { static_cast<float>(screenW), yf0 }, sc, { u1, v1 } });
        waterVerts.push_back({ { static_cast<float>(screenW), yf1 }, sc, { u1, v1 } });
        waterVerts.push_back({ { 0.0f, yf1 }, sc, { u0, v0 } });
        waterIdx.push_back(base); waterIdx.push_back(base + 1); waterIdx.push_back(base + 2);
        waterIdx.push_back(base); waterIdx.push_back(base + 2); waterIdx.push_back(base + 3);
    }

    if (useGeom && !waterIdx.empty()) {
        if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
        f.renderGeometry(renderer, assets.waterTex, waterVerts.data(), static_cast<int>(waterVerts.size()),
                         waterIdx.data(), static_cast<int>(waterIdx.size()));
    }

    // Gentle distance mist over the ocean so the far sea dissolves seamlessly into sky horizon
    for (int y = startY; y < screenH; y += kStripH) {
        int h = std::min(kStripH, screenH - y);
        float dy = static_cast<float>(y) - horizonY + 1.0f;
        float rowDist = (std::max(0.25f, relSeaEye) * focal) / dy;
        float fog = smoothstep(fogNear, fogFar, rowDist);
        if (fog <= 0.01f) continue;
        Color m = horMist.toColor();
        m.a = static_cast<uint8_t>(std::clamp(fog * 255.0f, 0.0f, 255.0f));
        fillRect2D(renderer, 0, y, screenW, h, m);
    }

    // 2. Golden sand beach (png_03) & animated lapping white surf foam (png_02) at cliff base (y = -kSeaDropM)
    if (!f.renderGeometry || relSeaEye <= 0.0f) return;
    std::vector<SDL_Vertex> sandVerts, foamVerts;
    std::vector<int> sandIdx, foamIdx;
    sandVerts.reserve(1024); foamVerts.reserve(1024);
    sandIdx.reserve(1536);   foamIdx.reserve(1536);

    const float zMin = std::min(state.camPos.z - 165.0f, state.boulderPos.z - 45.0f);
    const float zMax = std::max(state.camPos.z + 230.0f, state.boulderPos.z + 45.0f);
    float z = zMin;
    while (z < zMax) {
        float distCam = std::abs(z - state.camPos.z);
        float dz = (distCam < 44.0f) ? 2.5f : ((distCam < 105.0f) ? 5.8f : 14.0f);
        float z1 = std::min(zMax, z + dz);
        float dist = std::abs(0.5f * (z + z1) - state.camPos.z);
        float fog = smoothstep(fogNear * 0.90f, std::max(210.0f, fogFar * 1.10f), dist);
        if (fog < 0.97f) {
            auto [v0, v1] = mirrorSegV(z, z1, kLayerTileLenM);
            float alpha = 1.0f - fog;
            for (int side = -1; side <= 1; side += 2) {
                float sx0 = cliffBotX(z, side) - side * 0.18f;
                float sx1 = cliffBotX(z1, side) - side * 0.18f;
                float ox0 = sx0 + side * kSandWidthM;
                float ox1 = sx1 + side * kSandWidthM;

                // Cliff shadows cast gently onto the shaded right beach
                float shade = (side < 0) ? 1.0f : 0.72f;
                ColorF innerCol(shade * 0.78f, shade * 0.76f, shade * 0.74f, alpha);
                ColorF outerCol(shade * 1.00f, shade * 0.98f, shade * 0.95f, alpha);

                if (assets.cliffTex) {
                    float uIn  = (side < 0) ? 0.167f : 0.828f;
                    float uOut = (side < 0) ? 0.130f : 0.864f;
                    WorldQuad sq;
                    sq.tex = assets.cliffTex;
                    sq.p[0] = { sx0, -kSeaDropM, z  }; sq.u[0] = uIn;  sq.v[0] = v0; sq.c[0] = innerCol;
                    sq.p[1] = { ox0, -kSeaDropM, z  }; sq.u[1] = uOut; sq.v[1] = v0; sq.c[1] = outerCol;
                    sq.p[2] = { ox1, -kSeaDropM, z1 }; sq.u[2] = uOut; sq.v[2] = v1; sq.c[2] = outerCol;
                    sq.p[3] = { sx1, -kSeaDropM, z1 }; sq.u[3] = uIn;  sq.v[3] = v1; sq.c[3] = innerCol;
                    emitClippedQuad(sq, state, horizonY, focal, screenW, sandVerts, sandIdx);
                }

                // Animated lapping white foam & shallow turquoise surge from png_02
                if (assets.waterTex) {
                    float tide0 = std::sin(state.timeSec * 1.45f + z  * 0.24f + side * 1.1f) * 0.42f;
                    float tide1 = std::sin(state.timeSec * 1.45f + z1 * 0.24f + side * 1.1f) * 0.42f;
                    float fIn0  = sx0 + side * (1.25f + tide0);
                    float fIn1  = sx1 + side * (1.25f + tide1);
                    float fOut0 = sx0 + side * (5.80f + tide0 * 0.5f);
                    float fOut1 = sx1 + side * (5.80f + tide1 * 0.5f);
                    float fuIn  = (side < 0) ? 0.165f : 0.828f;
                    float fuOut = (side < 0) ? 0.080f : 0.916f;
                    ColorF fc(1.0f, 1.0f, 1.0f, alpha * 0.96f);
                    WorldQuad fq;
                    fq.tex = assets.waterTex;
                    fq.p[0] = { fIn0,  -kSeaDropM + 0.02f, z  }; fq.u[0] = fuIn;  fq.v[0] = v0; fq.c[0] = fc;
                    fq.p[1] = { fOut0, -kSeaDropM + 0.02f, z  }; fq.u[1] = fuOut; fq.v[1] = v0; fq.c[1] = fc;
                    fq.p[2] = { fOut1, -kSeaDropM + 0.02f, z1 }; fq.u[2] = fuOut; fq.v[2] = v1; fq.c[2] = fc;
                    fq.p[3] = { fIn1,  -kSeaDropM + 0.02f, z1 }; fq.u[3] = fuIn;  fq.v[3] = v1; fq.c[3] = fc;
                    emitClippedQuad(fq, state, horizonY, focal, screenW, foamVerts, foamIdx);
                }
            }
        }
        z = z1;
    }

    if (assets.cliffTex && !sandIdx.empty()) {
        f.renderGeometry(renderer, assets.cliffTex, sandVerts.data(), static_cast<int>(sandVerts.size()),
                         sandIdx.data(), static_cast<int>(sandIdx.size()));
    }
    if (assets.waterTex && !foamIdx.empty()) {
        f.renderGeometry(renderer, assets.waterTex, foamVerts.data(), static_cast<int>(foamVerts.size()),
                         foamIdx.data(), static_cast<int>(foamIdx.size()));
    }
}

// Soft hazy pastel Mediterranean mountain islands on the distant ocean horizon for cinematic Disney depth.
void FPRenderer::renderDistantIslands(SDL_Renderer* renderer, const FPState& state,
                                      float horizonY, float focal, const Vec3f& sunDir,
                                      int screenW, int screenH) {
    auto& f = sdl();
    if (!f.renderGeometry) return;
    (void)screenH;

    const float sy = std::sin(state.yaw);
    const float cy = std::cos(state.yaw);
    Vec3f fwdFlat = { sy, 0.0f, cy };
    Vec3f right   = { cy, 0.0f, -sy };

    std::vector<SDL_Vertex> verts;
    std::vector<int> idxs;
    verts.reserve(512);
    idxs.reserve(768);

    auto pushTri = [&](const Vec3f& a, const Vec3f& b, const Vec3f& c,
                       const ColorF& ca, const ColorF& cb, const ColorF& cc) {
        ClipVertex inV[3];
        Vec3f pts[3] = { a, b, c };
        ColorF cs[3] = { ca, cb, cc };
        bool any = false;
        for (int i = 0; i < 3; ++i) {
            Vec3f d = pts[i] - state.camPos;
            inV[i].cam = { Vec3f::dot(d, right), d.y, Vec3f::dot(d, fwdFlat) };
            inV[i].r = cs[i].r; inV[i].g = cs[i].g; inV[i].b = cs[i].b; inV[i].a = cs[i].a;
            if (inV[i].cam.z >= kNearPlane) any = true;
        }
        if (!any) return;
        ClipVertex clipped[8];
        int cnt = clipPolyNear(inV, 3, clipped, kNearPlane);
        if (cnt < 3) return;
        int base = static_cast<int>(verts.size());
        for (int i = 0; i < cnt; ++i) {
            float invZ = 1.0f / std::max(kNearPlane, clipped[i].cam.z);
            SDL_Vertex sv;
            sv.position = { screenW * 0.5f + clipped[i].cam.x * invZ * focal, horizonY - clipped[i].cam.y * invZ * focal };
            sv.color = ColorF(clipped[i].r, clipped[i].g, clipped[i].b, clipped[i].a).toSDL();
            sv.tex_coord = { 0.0f, 0.0f };
            verts.push_back(sv);
        }
        for (int i = 1; i + 1 < cnt; ++i) {
            idxs.push_back(base); idxs.push_back(base + i); idxs.push_back(base + i + 1);
        }
    };

    const float seaY = -kSeaDropM;
    struct IslandSpec { float ang; float dist; float widthRad; float height; float phase; };
    static constexpr IslandSpec kIslands[] = {
        { -1.08f, 205.0f, 0.56f, 21.0f, 0.4f },
        { -0.58f, 232.0f, 0.42f, 14.0f, 1.8f },
        {  0.76f, 215.0f, 0.62f, 24.0f, 2.7f },
        {  1.48f, 198.0f, 0.48f, 18.0f, 0.9f },
        {  2.26f, 228.0f, 0.68f, 26.0f, 3.5f },
        { -2.18f, 212.0f, 0.58f, 22.0f, 4.2f },
        {  3.02f, 225.0f, 0.60f, 19.0f, 5.1f }
    };

    // Two-layer atmospheric coastal islands: pale distant lavender ridge behind softer teal-blue nearshore peaks
    // (always keeps b > r so the soil shader mask never touches distant hazy islands!)
    constexpr int kSegs = 18;
    for (int layer = 0; layer < 2; ++layer) {
        float distMul = (layer == 0) ? 1.12f : 1.00f;
        float hMul    = (layer == 0) ? 1.28f : 0.94f;
        float angOff  = (layer == 0) ? 0.24f : 0.0f;
        float layerA  = (layer == 0) ? 0.56f : 0.84f;

        for (const auto& isl : kIslands) {
            float ang = isl.ang + angOff;
            float dist = isl.dist * distMul;
            Vec3f dir = { std::sin(ang), 0.0f, std::cos(ang) };
            Vec3f tang = { std::cos(ang), 0.0f, -std::sin(ang) };
            float sunAmt = std::clamp(Vec3f::dot(dir, sunDir) * 0.5f + 0.5f, 0.0f, 1.0f);
            float halfW = dist * isl.widthRad * (layer == 0 ? 0.58f : 0.50f);
            Vec3f center = { state.camPos.x + dir.x * dist, seaY, state.camPos.z + dir.z * dist };

            ColorF mistBase = (layer == 0)
                ? ColorF(0.66f, 0.80f, 0.94f, 0.42f)
                : ColorF::lerp(ColorF(0.56f, 0.76f, 0.92f, 0.62f), ColorF(0.70f, 0.80f, 0.94f, 0.64f), sunAmt);
            ColorF ridgeLit = (layer == 0)
                ? ColorF(0.62f, 0.75f, 0.92f, layerA)
                : ColorF::lerp(ColorF(0.50f, 0.68f, 0.88f, layerA), ColorF(0.74f, 0.77f, 0.93f, layerA), sunAmt);
            ColorF ridgeShd = (layer == 0)
                ? ColorF(0.52f, 0.67f, 0.88f, layerA)
                : ColorF(0.38f, 0.55f, 0.78f, layerA);

            auto ridgeHeight = [&](float u) -> float {
                float env = std::pow(std::max(0.0f, std::sin(u * kPi)), 1.35f);
                float und = 0.62f + 0.24f * std::sin(u * kPi * 2.8f + isl.phase + layer * 1.4f)
                          + 0.14f * std::cos(u * kPi * 5.2f - isl.phase * 0.7f);
                return isl.height * hMul * env * std::max(0.25f, und);
            };

            for (int s = 0; s < kSegs; ++s) {
                float u0 = static_cast<float>(s) / kSegs;
                float u1 = static_cast<float>(s + 1) / kSegs;
                float h0 = ridgeHeight(u0);
                float h1 = ridgeHeight(u1);
                Vec3f b0 = center + tang * ((u0 * 2.0f - 1.0f) * halfW);
                Vec3f b1 = center + tang * ((u1 * 2.0f - 1.0f) * halfW);
                Vec3f p0 = b0 + Vec3f(0.0f, h0, 0.0f);
                Vec3f p1 = b1 + Vec3f(0.0f, h1, 0.0f);
                ColorF c0 = ColorF::lerp(ridgeLit, ridgeShd, u0);
                ColorF c1 = ColorF::lerp(ridgeLit, ridgeShd, u1);
                ColorF mb0 = mistBase; mb0.a *= std::sin(u0 * kPi);
                ColorF mb1 = mistBase; mb1.a *= std::sin(u1 * kPi);
                c0.a *= smoothstep(0.0f, 0.18f, u0) * smoothstep(1.0f, 0.82f, u0);
                c1.a *= smoothstep(0.0f, 0.18f, u1) * smoothstep(1.0f, 0.82f, u1);

                pushTri(b0, p0, p1, mb0, c0, c1);
                pushTri(b0, p1, b1, mb0, c1, mb1);
            }
        }
    }

    if (!verts.empty() && !idxs.empty()) {
        if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
        f.renderGeometry(renderer, nullptr, verts.data(), static_cast<int>(verts.size()),
                         idxs.data(), static_cast<int>(idxs.size()));
    }
}

// Renders lively splashing 3D fish AND breaching playful dolphins arcing out of the turquoise ocean,
// complete with wagging forked tails, expanding white foam splash rings, and sparkling water droplets.
// Drawn strictly before renderPlateauAndCliffs so wildlife behind the mountain slope stays naturally occluded.
void FPRenderer::renderSeaWildlife(SDL_Renderer* renderer, const FPState& state,
                                   float horizonY, float focal, const Vec3f& sunDir,
                                   int screenW, int screenH) {
    auto& f = sdl();
    if (!f.renderGeometry) return;
    (void)screenH;

    const float sy = std::sin(state.yaw);
    const float cy = std::cos(state.yaw);
    Vec3f fwdFlat = { sy, 0.0f, cy };
    Vec3f right   = { cy, 0.0f, -sy };

    std::vector<SDL_Vertex> verts;
    std::vector<int> idxs;
    verts.reserve(1536);
    idxs.reserve(2304);

    auto pushTri = [&](const Vec3f& a, const Vec3f& b, const Vec3f& c, const ColorF& col) {
        ClipVertex inV[3];
        Vec3f pts[3] = { a, b, c };
        bool any = false;
        for (int i = 0; i < 3; ++i) {
            Vec3f d = pts[i] - state.camPos;
            inV[i].cam = { Vec3f::dot(d, right), d.y, Vec3f::dot(d, fwdFlat) };
            inV[i].r = col.r; inV[i].g = col.g; inV[i].b = col.b; inV[i].a = col.a;
            if (inV[i].cam.z >= kNearPlane) any = true;
        }
        if (!any) return;
        ClipVertex clipped[8];
        int cnt = clipPolyNear(inV, 3, clipped, kNearPlane);
        if (cnt < 3) return;
        int base = static_cast<int>(verts.size());
        for (int i = 0; i < cnt; ++i) {
            float invZ = 1.0f / std::max(kNearPlane, clipped[i].cam.z);
            SDL_Vertex sv;
            sv.position = { screenW * 0.5f + clipped[i].cam.x * invZ * focal, horizonY - clipped[i].cam.y * invZ * focal };
            sv.color = ColorF(clipped[i].r, clipped[i].g, clipped[i].b, clipped[i].a).toSDL();
            sv.tex_coord = { 0.0f, 0.0f };
            verts.push_back(sv);
        }
        for (int i = 1; i + 1 < cnt; ++i) {
            idxs.push_back(base); idxs.push_back(base + i); idxs.push_back(base + i + 1);
        }
    };

    auto pushRing = [&](const Vec3f& center, float innerR, float outerR, const ColorF& col) {
        constexpr int kSegs = 12;
        for (int s = 0; s < kSegs; ++s) {
            float a0 = static_cast<float>(s) * (kTwoPi / kSegs);
            float a1 = static_cast<float>(s + 1) * (kTwoPi / kSegs);
            Vec3f i0 = { center.x + std::cos(a0) * innerR, center.y, center.z + std::sin(a0) * innerR };
            Vec3f o0 = { center.x + std::cos(a0) * outerR, center.y, center.z + std::sin(a0) * outerR };
            Vec3f o1 = { center.x + std::cos(a1) * outerR, center.y, center.z + std::sin(a1) * outerR };
            Vec3f i1 = { center.x + std::cos(a1) * innerR, center.y, center.z + std::sin(a1) * innerR };
            pushTri(i0, o0, o1, col);
            pushTri(i0, o1, i1, col);
        }
    };

    auto pushSplashDroplets = [&](const Vec3f& origin, float age, int seed, float alpha) {
        if (age <= 0.0f || age > 0.72f) return;
        float fade = (1.0f - age / 0.72f) * alpha;
        ColorF dropCol(0.98f, 0.99f, 1.0f, fade * 0.92f);
        for (int d = 0; d < 7; ++d) {
            float ang = hash2D(d, seed, 5101) * kTwoPi;
            float spd = 1.6f + hash2D(d, seed, 5113) * 2.1f;
            float vy0 = 3.8f + hash2D(d, seed, 5129) * 2.4f;
            float dx = std::cos(ang) * spd * age;
            float dz = std::sin(ang) * spd * age;
            float dy = vy0 * age - 5.2f * age * age;
            if (dy < -0.1f) continue;
            Vec3f p = origin + Vec3f(dx, dy, dz);
            float sz = 0.14f + (1.0f - age / 0.72f) * 0.10f;
            pushTri(p + Vec3f(0, sz, 0), p + Vec3f(-sz, -sz * 0.6f, 0), p + Vec3f(sz, -sz * 0.6f, 0), dropCol);
            pushTri(p + Vec3f(0, sz, 0), p + Vec3f(0, -sz * 0.6f, -sz), p + Vec3f(0, -sz * 0.6f, sz), dropCol);
        }
    };

    constexpr int kFishCount = 22;
    const float seaY = -kSeaDropM;
    for (int i = 0; i < kFishCount; ++i) {
        int side = (i % 2 == 0) ? 1 : -1;
        float cycle = 3.1f + hash2D(i, 11, 6101) * 2.4f;
        float phase = std::fmod(state.timeSec + hash2D(i, 23, 6113) * cycle, cycle);
        float jumpDur = 1.18f;

        // World-anchored sliding band following camera along the coastline so fish always jump nearby
        float zSpan = 108.0f;
        float rawZ = hash2D(i, 37, 6131) * zSpan;
        float baseOffset = std::fmod(rawZ - state.camPos.z + 18.0f + zSpan * 100.0f, zSpan) - 18.0f;
        float z0 = state.camPos.z + baseOffset;
        float offShore = 4.2f + hash2D(i, 47, 6143) * 24.0f;
        float x0 = cliffBotX(z0, side) + side * offShore;

        float arcAng = (hash2D(i, 59, 6151) - 0.5f) * 2.4f + (side > 0 ? 0.4f : -0.4f);
        float arcLen = 4.4f + hash2D(i, 67, 6163) * 3.0f;
        float arcH = 1.65f + hash2D(i, 79, 6173) * 1.45f;
        Vec3f dirFlat = { std::sin(arcAng), 0.0f, std::cos(arcAng) };
        Vec3f startPos = { x0, seaY, z0 };
        Vec3f endPos = startPos + dirFlat * arcLen;

        float dist = (startPos - state.camPos).length();
        if (dist > 115.0f || dist < 2.0f) continue;
        float alpha = 1.0f - smoothstep(60.0f, 115.0f, dist);

        // 1. Expanding white splash rings & droplets on leap-out
        if (phase >= 0.0f && phase < 0.95f) {
            float rf = phase / 0.95f;
            ColorF rc(0.96f, 0.99f, 1.0f, alpha * (1.0f - rf) * 0.85f);
            pushRing(startPos + Vec3f(0, 0.06f, 0), 0.25f + rf * 1.9f, 0.55f + rf * 2.5f, rc);
            pushSplashDroplets(startPos, phase, i * 17 + 1, alpha);
        }

        // 2. Expanding white splash rings & droplets on dive-in re-entry
        float diveAge = phase - jumpDur;
        if (diveAge >= 0.0f && diveAge < 1.05f) {
            float rf = diveAge / 1.05f;
            ColorF rc(0.96f, 0.99f, 1.0f, alpha * (1.0f - rf) * 0.90f);
            pushRing(endPos + Vec3f(0, 0.06f, 0), 0.30f + rf * 2.2f, 0.65f + rf * 2.9f, rc);
            pushSplashDroplets(endPos, diveAge, i * 17 + 9, alpha);
        }

        // 3. Airborne leaping 3D fish body following parabolic arc & velocity tangent
        if (phase <= jumpDur) {
            float u = phase / jumpDur;
            float yArc = 4.0f * arcH * u * (1.0f - u);
            float dyDu = 4.0f * arcH * (1.0f - 2.0f * u);
            Vec3f fPos = startPos + dirFlat * (arcLen * u) + Vec3f(0.0f, yArc, 0.0f);
            Vec3f fVel = (dirFlat * arcLen + Vec3f(0.0f, dyDu, 0.0f)).normalized();
            Vec3f fSide = Vec3f::cross(Vec3f(0.0f, 1.0f, 0.0f), fVel);
            if (fSide.lengthSq() < 1e-4f) fSide = { 1.0f, 0.0f, 0.0f };
            fSide = fSide.normalized();
            Vec3f fUp = Vec3f::cross(fVel, fSide).normalized();

            float scale = 0.95f + hash2D(i, 89, 6197) * 0.62f;
            float wag = std::sin(state.timeSec * 22.0f + i * 2.1f) * (0.20f * scale);
            float sunGlint = std::max(0.0f, Vec3f::dot(fSide, sunDir)) * 0.25f;

            ColorF backCol, bellyCol, finCol;
            switch (i % 3) {
                case 0:
                    backCol  = ColorF(0.14f + sunGlint, 0.56f + sunGlint, 0.86f, alpha);
                    bellyCol = ColorF(0.95f, 0.98f, 1.00f, alpha);
                    finCol   = ColorF(0.32f, 0.78f, 0.95f, alpha);
                    break;
                case 1:
                    backCol  = ColorF(0.96f, 0.44f, 0.30f, alpha);
                    bellyCol = ColorF(1.00f, 0.94f, 0.78f, alpha);
                    finCol   = ColorF(1.00f, 0.72f, 0.32f, alpha);
                    break;
                default:
                    backCol  = ColorF(0.20f + sunGlint, 0.66f + sunGlint, 0.76f, alpha);
                    bellyCol = ColorF(0.96f, 0.99f, 0.98f, alpha);
                    finCol   = ColorF(0.88f, 0.94f, 0.98f, alpha);
                    break;
            }

            Vec3f nose   = fPos + fVel * (0.95f * scale);
            Vec3f midTop = fPos + fUp  * (0.34f * scale);
            Vec3f midBot = fPos - fUp  * (0.28f * scale);
            Vec3f midL   = fPos - fSide * (0.19f * scale);
            Vec3f midR   = fPos + fSide * (0.19f * scale);
            Vec3f tailB  = fPos - fVel * (0.72f * scale) + fSide * (wag * 0.5f);
            Vec3f tailT  = fPos - fVel * (1.28f * scale) + fUp * (0.40f * scale) + fSide * wag;
            Vec3f tailD  = fPos - fVel * (1.28f * scale) - fUp * (0.36f * scale) + fSide * wag;
            Vec3f dorsal = fPos - fVel * (0.12f * scale) + fUp * (0.64f * scale);

            // Plump streamlined body diamond facets (sunlit iridescent belly & vivid dorsal back)
            pushTri(nose, midTop, midL, backCol);
            pushTri(nose, midR, midTop, backCol);
            pushTri(nose, midL, midBot, bellyCol);
            pushTri(nose, midBot, midR, bellyCol);
            pushTri(midTop, tailB, midL, backCol);
            pushTri(midTop, midR, tailB, backCol);
            pushTri(midL, tailB, midBot, bellyCol);
            pushTri(midBot, tailB, midR, bellyCol);
            // Dorsal fin & wagging forked tail
            pushTri(fPos + fVel * (0.26f * scale) + fUp * (0.24f * scale), dorsal, fPos - fVel * (0.36f * scale) + fUp * (0.18f * scale), finCol);
            pushTri(tailB, tailT, fPos - fVel * (0.98f * scale) + fSide * (wag * 0.85f), finCol);
            pushTri(tailB, fPos - fVel * (0.98f * scale) + fSide * (wag * 0.85f), tailD, finCol);
        }
    }

    // 6 joyful breaching 3D dolphins arcing in graceful pairs above the sparkling turquoise ocean
    constexpr int kDolphins = 6;
    for (int i = 0; i < kDolphins; ++i) {
        int side = (i % 2 == 0) ? -1 : 1;
        int pairIdx = i / 2;
        float cycle = 5.4f + (pairIdx % 2) * 1.1f;
        float phase = std::fmod(state.timeSec + pairIdx * 2.15f + (i % 2) * 0.35f, cycle);
        float jumpDur = 1.65f;

        float zSpan = 128.0f;
        float rawZ = hash2D(pairIdx, side, 7207) * zSpan;
        float baseOffset = std::fmod(rawZ - state.camPos.z + 24.0f + zSpan * 100.0f, zSpan) - 24.0f;
        float z0 = state.camPos.z + baseOffset + (i % 2) * 2.2f;
        float offShore = 12.0f + hash2D(pairIdx, 9, 7219) * 26.0f + (i % 2) * 2.6f;
        float x0 = cliffBotX(z0, side) + side * offShore;

        float arcLen = 10.5f;
        float arcH = 4.2f;
        Vec3f dirFlat = { side * 0.25f, 0.0f, 0.968f };
        Vec3f startPos = { x0, seaY, z0 };
        Vec3f endPos = startPos + dirFlat * arcLen;

        float dist = (startPos - state.camPos).length();
        if (dist > 145.0f || dist < 3.0f) continue;
        float alpha = 1.0f - smoothstep(82.0f, 145.0f, dist);

        if (phase >= 0.0f && phase < 1.25f) {
            float rf = phase / 1.25f;
            ColorF rc(0.97f, 0.99f, 1.0f, alpha * (1.0f - rf) * 0.92f);
            pushRing(startPos + Vec3f(0, 0.08f, 0), 0.55f + rf * 3.4f, 1.20f + rf * 4.4f, rc);
            pushSplashDroplets(startPos, phase * 0.72f, 300 + i * 19, alpha);
        }
        float diveAge = phase - jumpDur;
        if (diveAge >= 0.0f && diveAge < 1.35f) {
            float rf = diveAge / 1.35f;
            ColorF rc(0.97f, 0.99f, 1.0f, alpha * (1.0f - rf) * 0.95f);
            pushRing(endPos + Vec3f(0, 0.08f, 0), 0.65f + rf * 3.8f, 1.35f + rf * 4.9f, rc);
            pushSplashDroplets(endPos, diveAge * 0.72f, 350 + i * 19, alpha);
        }
        if (phase <= jumpDur) {
            float u = phase / jumpDur;
            float yArc = 4.0f * arcH * u * (1.0f - u);
            float dyDu = 4.0f * arcH * (1.0f - 2.0f * u);
            Vec3f dPos = startPos + dirFlat * (arcLen * u) + Vec3f(0.0f, yArc, 0.0f);
            Vec3f dVel = (dirFlat * arcLen + Vec3f(0.0f, dyDu, 0.0f)).normalized();
            Vec3f dSide = Vec3f::cross(Vec3f(0.0f, 1.0f, 0.0f), dVel).normalized();
            Vec3f dUp = Vec3f::cross(dVel, dSide).normalized();
            float sunGl = std::max(0.0f, Vec3f::dot(dUp, sunDir)) * 0.22f;

            ColorF backC(0.32f + sunGl, 0.48f + sunGl, 0.66f, alpha);
            ColorF bellyC(0.93f, 0.96f, 0.98f, alpha);
            ColorF finC(0.24f, 0.39f, 0.56f, alpha);

            Vec3f beak  = dPos + dVel * 2.15f - dUp * 0.12f;
            Vec3f head  = dPos + dVel * 1.45f + dUp * 0.38f;
            Vec3f topM  = dPos + dUp * 0.58f;
            Vec3f botM  = dPos - dUp * 0.44f;
            Vec3f lMid  = dPos - dSide * 0.44f;
            Vec3f rMid  = dPos + dSide * 0.44f;
            Vec3f tailB = dPos - dVel * 1.95f - dUp * 0.10f;
            Vec3f flukeL = tailB - dVel * 0.72f - dSide * 0.78f;
            Vec3f flukeR = tailB - dVel * 0.72f + dSide * 0.78f;
            Vec3f dorsal = dPos - dVel * 0.22f + dUp * 1.18f;

            pushTri(beak, head, lMid, backC);
            pushTri(beak, rMid, head, backC);
            pushTri(beak, lMid, botM, bellyC);
            pushTri(beak, botM, rMid, bellyC);
            pushTri(head, topM, lMid, backC);
            pushTri(head, rMid, topM, backC);
            pushTri(topM, tailB, lMid, backC);
            pushTri(topM, rMid, tailB, backC);
            pushTri(lMid, tailB, botM, bellyC);
            pushTri(botM, tailB, rMid, bellyC);
            pushTri(dPos + dVel * 0.30f + dUp * 0.45f, dorsal, dPos - dVel * 0.55f + dUp * 0.32f, finC);
            pushTri(tailB, flukeL, flukeR, finC);
        }
    }

    if (!verts.empty() && !idxs.empty()) {
        if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
        f.renderGeometry(renderer, nullptr, verts.data(), static_cast<int>(verts.size()),
                         idxs.data(), static_cast<int>(idxs.size()));
    }
}

// Builds elevated mountain plateau (y = 0) using original png_03 meadow + png_14 dirt road
// AND steep plunging vertical cliff walls (y = 0 down to y = -kSeaDropM) using png_03's
// authentic dark earthy cliff overhang, depth-sorted back-to-front with directional lighting.
void FPRenderer::renderPlateauAndCliffs(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                                        float horizonY, float focal, const Vec3f& sunDir,
                                        int screenW, int screenH) {
    auto& f = sdl();
    if (!f.renderGeometry) return;
    (void)screenH;

    std::vector<WorldQuad> cliffQuads, meadowQuads, roadQuads;
    cliffQuads.reserve(256);
    meadowQuads.reserve(128);
    roadQuads.reserve(256);

    // Always cover both a wide range around the camera AND the boulder position so the platform
    // never unloads beneath the boulder when running far ahead without it!
    const float zMin = std::min(state.camPos.z - 165.0f, state.boulderPos.z - 50.0f);
    const float zMax = std::max(state.camPos.z + 235.0f, state.boulderPos.z + 50.0f);
    const float fogScale = std::max(1.0f, std::max(1.5f, state.camPos.y) / 3.8f);
    const float fogNear = std::max(72.0f, 48.0f * fogScale);
    const float fogFar  = std::max(220.0f, 165.0f * fogScale);

    auto pushBand = [&](float z0, float z1) {
        if (z1 - z0 < 0.02f) return;
        float zMid = 0.5f * (z0 + z1);
        float distMid = std::abs(zMid - state.camPos.z);
        bool keepForBoulder = (std::abs(zMid - state.boulderPos.z) <= 40.0f);
        float fog = keepForBoulder ? 0.0f : smoothstep(fogNear, fogFar, distMid);
        if (!keepForBoulder && fog >= 0.995f) return;
        float alpha = 1.0f - fog * 0.92f;

        auto [vLayer0, vLayer1] = mirrorSegV(z0, z1, kLayerTileLenM);
        float lt0 = cliffTopX(z0, -1), lt1 = cliffTopX(z1, -1);
        float rt0 = cliffTopX(z0, +1), rt1 = cliffTopX(z1, +1);
        float lb0 = cliffBotX(z0, -1), lb1 = cliffBotX(z1, -1);
        float rb0 = cliffBotX(z0, +1), rb1 = cliffBotX(z1, +1);

        // 1. Left & right steep cliff walls plunging from rising plateauY(z) down to sea (-kSeaDropM)
        float py0 = plateauY(z0);
        float py1 = plateauY(z1);
        float pyMid = 0.5f * (py0 + py1);

        if (assets.cliffTex) {
            // Smooth 8-tier S-curve coastal hillside rounding off the meadow shoulder into the golden beach
            constexpr int kTiers = 8;
            auto slopeHeightAt = [](float py, float f) -> float {
                float s = f * f * (3.0f - 2.0f * f); // smooth S-curve shoulder -> sweeping waist -> flared toe
                return py + (-kSeaDropM - py) * s;
            };
            for (int side = -1; side <= 1; side += 2) {
                float tx0 = (side < 0) ? lt0 : rt0;
                float tx1 = (side < 0) ? lt1 : rt1;
                float bx0 = (side < 0) ? lb0 : rb0;
                float bx1 = (side < 0) ? lb1 : rb1;
                float uTop = (side < 0) ? 0.227f : 0.773f;
                float uBot = (side < 0) ? 0.168f : 0.824f;

                float coolR = (side > 0) ? 0.90f : 1.09f;
                float coolG = (side > 0) ? 0.96f : 1.02f;
                float coolB = (side > 0) ? 1.09f : 0.91f;

                for (int tr = 0; tr < kTiers; ++tr) {
                    float f0 = static_cast<float>(tr) / kTiers;
                    float f1 = static_cast<float>(tr + 1) / kTiers;
                    float y0a = slopeHeightAt(py0, f0);
                    float y0b = slopeHeightAt(py1, f0);
                    float y1b = slopeHeightAt(py1, f1);
                    float y1a = slopeHeightAt(py0, f1);
                    float x0a = tx0 + (bx0 - tx0) * f0;
                    float x0b = tx1 + (bx1 - tx1) * f0;
                    float x1b = tx1 + (bx1 - tx1) * f1;
                    float x1a = tx0 + (bx0 - tx0) * f1;
                    float u0 = uTop + (uBot - uTop) * f0;
                    float u1 = uTop + (uBot - uTop) * f1;

                    Vec3f tn = (side < 0)
                        ? Vec3f::cross(Vec3f(x1a - x0a, y1a - y0a, 0.0f), Vec3f(x0b - x0a, y0b - y0a, z1 - z0)).normalized()
                        : Vec3f::cross(Vec3f(x0b - x0a, y0b - y0a, z1 - z0), Vec3f(x1a - x0a, y1a - y0a, 0.0f)).normalized();
                    if (tn.y < 0.0f) tn = tn * -1.0f;
                    Vec3f tc = { 0.25f * (x0a + x0b + x1b + x1a), 0.25f * (y0a + y0b + y1b + y1a), zMid };
                    if (Vec3f::dot(tn, state.camPos - tc) <= 0.0f) continue;

                    float ndl = std::max(0.0f, Vec3f::dot(tn, sunDir));
                    // Bright sunlit warm-terracotta -> sandy-ochre coastal slope (eliminates dark muddy shadow bands!)
                    float baseLum = std::clamp(0.84f + ndl * 0.42f, 0.78f, 1.26f);
                    float s0 = 0.97f + 0.05f * std::sin(f0 * 6.2f + z0 * 0.14f + side);
                    float s1 = 0.97f + 0.05f * std::sin(f1 * 6.2f + z0 * 0.14f + side);
                    float s2 = 0.97f + 0.05f * std::sin(f1 * 6.2f + z1 * 0.14f + side);
                    float s3 = 0.97f + 0.05f * std::sin(f0 * 6.2f + z1 * 0.14f + side);
                    // Blend gently from warm meadow tones at the shoulder toward bright golden beach sand at the base
                    float sandR0 = 1.0f + f0 * 0.34f, sandG0 = 1.0f + f0 * 0.28f, sandB0 = 1.0f + f0 * 0.20f;
                    float sandR1 = 1.0f + f1 * 0.34f, sandG1 = 1.0f + f1 * 0.28f, sandB1 = 1.0f + f1 * 0.20f;
                    float ao0 = 1.02f - 0.06f * std::sin(f0 * kPi);
                    float ao1 = 1.02f - 0.06f * std::sin(f1 * kPi);

                    WorldQuad q;
                    q.tex = assets.cliffTex;
                    q.p[0] = { x0a, y0a, z0 }; q.u[0] = u0; q.v[0] = vLayer0;
                    q.p[1] = { x0b, y0b, z1 }; q.u[1] = u0; q.v[1] = vLayer1;
                    q.p[2] = { x1b, y1b, z1 }; q.u[2] = u1; q.v[2] = vLayer1;
                    q.p[3] = { x1a, y1a, z0 }; q.u[3] = u1; q.v[3] = vLayer0;
                    q.c[0] = { baseLum * coolR * s0 * ao0 * sandR0, baseLum * coolG * s0 * ao0 * sandG0, baseLum * coolB * s0 * ao0 * sandB0, alpha };
                    q.c[1] = { baseLum * coolR * s3 * ao0 * sandR0, baseLum * coolG * s3 * ao0 * sandG0, baseLum * coolB * s3 * ao0 * sandB0, alpha };
                    q.c[2] = { baseLum * coolR * s2 * ao1 * sandR1, baseLum * coolG * s2 * ao1 * sandG1, baseLum * coolB * s2 * ao1 * sandB1, alpha };
                    q.c[3] = { baseLum * coolR * s1 * ao1 * sandR1, baseLum * coolG * s1 * ao1 * sandG1, baseLum * coolB * s1 * ao1 * sandB1, alpha };
                    q.depth = (tc - state.camPos).lengthSq();
                    cliffQuads.push_back(q);
                }
            }

            // 2. Elevated brown meadow plateau following gentle mountain climb plateauY(z)
            // Subdivide across X so wide quads never shear/warp under SDL_RenderGeometry affine UVs when yaw turns.
            ColorF leftCol(1.09f, 1.03f, 0.92f, alpha);
            ColorF rightCol(0.86f, 0.90f, 0.94f, alpha);
            int mSubX = (distMid < 14.0f) ? 6 : ((distMid < 40.0f) ? 4 : 2);
            for (int ix = 0; ix < mSubX; ++ix) {
                float fx0 = static_cast<float>(ix) / mSubX;
                float fx1 = static_cast<float>(ix + 1) / mSubX;
                float u0 = 0.228f + (0.772f - 0.228f) * fx0;
                float u1 = 0.228f + (0.772f - 0.228f) * fx1;
                float x00 = lt0 + (rt0 - lt0) * fx0;
                float x10 = lt0 + (rt0 - lt0) * fx1;
                float x11 = lt1 + (rt1 - lt1) * fx1;
                float x01 = lt1 + (rt1 - lt1) * fx0;
                ColorF c0 = ColorF::lerp(leftCol, rightCol, fx0);
                ColorF c1 = ColorF::lerp(leftCol, rightCol, fx1);
                Vec3f mc = { 0.25f * (x00 + x10 + x11 + x01), pyMid, zMid };
                WorldQuad mq;
                mq.tex = assets.cliffTex;
                mq.p[0] = { x00, py0, z0 }; mq.u[0] = u0; mq.v[0] = vLayer0; mq.c[0] = c0;
                mq.p[1] = { x10, py0, z0 }; mq.u[1] = u1; mq.v[1] = vLayer0; mq.c[1] = c1;
                mq.p[2] = { x11, py1, z1 }; mq.u[2] = u1; mq.v[2] = vLayer1; mq.c[2] = c1;
                mq.p[3] = { x01, py1, z1 }; mq.u[3] = u0; mq.v[3] = vLayer1; mq.c[3] = c0;
                mq.depth = (mc - state.camPos).lengthSq();
                meadowQuads.push_back(mq);
            }
        } else {
            // Solid earthy fallback plateau & slope if cliffTex failed/pending so the platform never vanishes
            Vec3f mc = { 0.0f, pyMid, zMid };
            ColorF fbL = ColorF::fromByte(152, 114, 70); fbL.a = alpha;
            ColorF fbR = ColorF::fromByte(118, 92, 62);  fbR.a = alpha;
            ColorF fbBot = ColorF::fromByte(188, 152, 102); fbBot.a = alpha;
            WorldQuad mq;
            mq.p[0] = { lt0, py0, z0 }; mq.c[0] = fbL;
            mq.p[1] = { rt0, py0, z0 }; mq.c[1] = fbR;
            mq.p[2] = { rt1, py1, z1 }; mq.c[2] = fbR;
            mq.p[3] = { lt1, py1, z1 }; mq.c[3] = fbL;
            mq.depth = (mc - state.camPos).lengthSq();
            meadowQuads.push_back(mq);

            for (int side = -1; side <= 1; side += 2) {
                float tx0 = (side < 0) ? lt0 : rt0, tx1 = (side < 0) ? lt1 : rt1;
                float bx0 = (side < 0) ? lb0 : rb0, bx1 = (side < 0) ? lb1 : rb1;
                ColorF topC = (side < 0) ? fbL : fbR;
                WorldQuad cq;
                cq.p[0] = { tx0, py0, z0 }; cq.c[0] = topC;
                cq.p[1] = { tx1, py1, z1 }; cq.c[1] = topC;
                cq.p[2] = { bx1, -kSeaDropM, z1 }; cq.c[2] = fbBot;
                cq.p[3] = { bx0, -kSeaDropM, z0 }; cq.c[3] = fbBot;
                cq.depth = (Vec3f(0.5f * (tx0 + bx1), 0.5f * (pyMid - kSeaDropM), zMid) - state.camPos).lengthSq();
                cliffQuads.push_back(cq);
            }
        }

        // 3. Original dirt road (png_14) climbing seamlessly atop plateauY(z)
        // Adaptive X/Z micro-tessellation eliminates SDL_RenderGeometry 2D affine UV stretching when rotating the camera!
        if (assets.roadTex) {
            float rz = z0;
            while (rz < z1 - 0.01f) {
                int cell = static_cast<int>(std::floor((rz + 0.001f) / kRoadTileLenM));
                float rTileEnd = std::min(z1, static_cast<float>(cell + 1) * kRoadTileLenM);
                float dRoad = std::abs(rz - state.camPos.z);
                float maxDz = (dRoad < 11.0f) ? 0.42f : ((dRoad < 26.0f) ? 0.90f : ((dRoad < 56.0f) ? 1.90f : 4.20f));
                int rSubX = (dRoad < 11.0f) ? 10 : ((dRoad < 26.0f) ? 6 : ((dRoad < 56.0f) ? 4 : 2));
                float rNext = std::min(rTileEnd, rz + maxDz);
                auto [vr0, vr1] = mirrorSegV(rz, rNext, kRoadTileLenM);
                float ry0 = plateauY(rz);
                float ry1 = plateauY(rNext);
                float rMidZ = 0.5f * (rz + rNext);
                float rMidY = 0.5f * (ry0 + ry1);
                bool keepRoadForBoulder = (std::abs(rMidZ - state.boulderPos.z) <= 40.0f);
                float rFog = keepRoadForBoulder ? 0.0f : smoothstep(fogNear, fogFar, std::abs(rMidZ - state.camPos.z));
                float ra = 1.0f - rFog * 0.92f;
                ColorF lCol(1.04f, 1.02f, 0.96f, ra);
                ColorF rCol(0.92f, 0.92f, 0.94f, ra);
                for (int ix = 0; ix < rSubX; ++ix) {
                    float fx0 = static_cast<float>(ix) / rSubX;
                    float fx1 = static_cast<float>(ix + 1) / rSubX;
                    float x0 = -kRoadHalfWidthM + (2.0f * kRoadHalfWidthM) * fx0;
                    float x1 = -kRoadHalfWidthM + (2.0f * kRoadHalfWidthM) * fx1;
                    float u0 = 0.002f + (0.998f - 0.002f) * fx0;
                    float u1 = 0.002f + (0.998f - 0.002f) * fx1;
                    ColorF c0 = ColorF::lerp(lCol, rCol, fx0);
                    ColorF c1 = ColorF::lerp(lCol, rCol, fx1);
                    Vec3f rc = { 0.5f * (x0 + x1), rMidY, rMidZ };
                    WorldQuad rq;
                    rq.tex = assets.roadTex;
                    rq.p[0] = { x0, ry0, rz    }; rq.u[0] = u0; rq.v[0] = vr0; rq.c[0] = c0;
                    rq.p[1] = { x1, ry0, rz    }; rq.u[1] = u1; rq.v[1] = vr0; rq.c[1] = c1;
                    rq.p[2] = { x1, ry1, rNext }; rq.u[2] = u1; rq.v[2] = vr1; rq.c[2] = c1;
                    rq.p[3] = { x0, ry1, rNext }; rq.u[3] = u0; rq.v[3] = vr1; rq.c[3] = c0;
                    rq.depth = (rc - state.camPos).lengthSq();
                    roadQuads.push_back(rq);
                }
                rz = rNext;
            }
        }
    };

    float z = zMin;
    while (z < zMax) {
        float distCam = std::abs(z - state.camPos.z);
        float dz = (distCam < 14.0f) ? 1.15f : ((distCam < 42.0f) ? 2.4f : ((distCam < 105.0f) ? 5.6f : 14.0f));
        float nextZ = std::min(zMax, z + dz);
        int cell = static_cast<int>(std::floor((z + 0.001f) / kLayerTileLenM));
        float boundaryZ = static_cast<float>(cell + 1) * kLayerTileLenM;
        if (boundaryZ < nextZ - 0.05f && boundaryZ > z + 0.05f) {
            pushBand(z, boundaryZ);
            pushBand(boundaryZ, nextZ);
        } else {
            pushBand(z, nextZ);
        }
        z = nextZ;
    }

    auto drawBatch = [&](std::vector<WorldQuad>& list, SDL_Texture* tex, bool allowFallback) {
        if (list.empty() || (!tex && !allowFallback)) return;
        std::sort(list.begin(), list.end(), [](const WorldQuad& a, const WorldQuad& b) {
            return a.depth > b.depth;
        });
        std::vector<SDL_Vertex> verts;
        std::vector<int> idxs;
        verts.reserve(list.size() * 4);
        idxs.reserve(list.size() * 6);
        for (const auto& q : list) {
            emitClippedQuad(q, state, horizonY, focal, screenW, verts, idxs);
        }
        if (!idxs.empty()) {
            f.renderGeometry(renderer, tex, verts.data(), static_cast<int>(verts.size()),
                             idxs.data(), static_cast<int>(idxs.size()));
        }
    };

    // Strict layered order: Hillside Slope -> Elevated Meadow -> Dirt Road (always cleanly on top)
    if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
    drawBatch(cliffQuads, assets.cliffTex, true);
    drawBatch(meadowQuads, assets.cliffTex, true);
    drawBatch(roadQuads, assets.roadTex, false);
}

void FPRenderer::renderSpritesAndBoulder(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                                         float horizonY, float focal, const Vec3f& sunDir,
                                         int screenW, int screenH) {
    std::vector<FloraItem> items;
    items.reserve(1600);

    // Match decoration loading distance to the full visible mountain range ahead & around the boulder
    constexpr float kDrawDist = 230.0f;
    constexpr float kBackDist = 120.0f;
    const float zMinFlora = std::min(state.camPos.z - kBackDist, state.boulderPos.z - 45.0f);
    const float zMaxFlora = std::max(state.camPos.z + kDrawDist, state.boulderPos.z + 45.0f);
    int czMin = static_cast<int>(std::floor(zMinFlora / 2.8f));
    int czMax = static_cast<int>(std::floor(zMaxFlora / 2.8f));

    // Original 8 flora, grass & stone sprites (png_05..12) densely carpeting the meadow all the way to the ridge
    for (int cz = czMin; cz <= czMax; ++cz) {
        float cellZ = static_cast<float>(cz) * 2.8f;
        float distZ = std::abs(cellZ - state.camPos.z);
        bool nearBoulder = (std::abs(cellZ - state.boulderPos.z) <= 45.0f);
        int slotStep = (nearBoulder || distZ < 80.0f) ? 1 : ((distZ < 145.0f) ? 2 : 3);
        for (int side = -1; side <= 1; side += 2) {
            for (int slot = 0; slot < 10; slot += slotStep) {
                if (hash2D(cz * 11 + slot, side, 1201) < 0.14f) continue;

                float fx = hash2D(cz, side * 13 + slot, 1213);
                float fz = hash2D(cz, side * 29 + slot, 1223);
                float z = cellZ + fz * 2.8f;
                float edgeLimit = std::abs(cliffTopX(z, side)) - 0.52f;
                float maxSpan = std::max(0.5f, edgeLimit - kMeadowInnerM);
                float x = side * (kMeadowInnerM + fx * maxSpan);

                Proj2D pr;
                if (!projectWorld3D(x, plateauY(z), z, state, horizonY, focal, screenW, pr)) continue;
                int spIdx = static_cast<int>(hash2D(cz * 3 + slot, side * 5, 1237) * FPAssets::kPropCount) % FPAssets::kPropCount;
                float maxItemDist = (spIdx >= 5 && !nearBoulder) ? 145.0f : kDrawDist;
                if (pr.depth > maxItemDist || pr.sx < -90 || pr.sx > screenW + 90) continue;

                const auto& sp = assets.props[spIdx];
                if (!sp.tex) continue;

                float sv = 0.80f + 0.44f * hash2D(cz * 7 + slot, side * 19, 1301);
                float wp = x * 0.65f + z * 0.42f;
                items.push_back({ pr.depth, pr.sx, pr.sy, pr.scale, sp.tex, sp.w, sp.h, spIdx, sv, wp, false });
            }
        }
    }

    if (!state.boulderFalling && !state.boulderOnSlope) {
        Proj2D bPr;
        float boulderGroundY = terrainY(state.boulderPos.x, state.boulderPos.z);
        if (projectWorld3D(state.boulderPos.x, boulderGroundY, state.boulderPos.z, state, horizonY, focal, screenW, bPr)) {
            items.push_back({ bPr.depth, bPr.sx, bPr.sy, bPr.scale, nullptr, 0, 0, -1, 1.0f, 0.0f, true });
        }
    }

    std::sort(items.begin(), items.end(), [](const FloraItem& a, const FloraItem& b) {
        return a.depth > b.depth;
    });

    for (const auto& it : items) {
        if (it.isBoulder) {
            renderBoulder3D(renderer, assets, state, horizonY, focal, sunDir, screenW, screenH);
            continue;
        }

        bool isStone = (it.kind >= 5);
        float heightM = (isStone ? 0.42f : (it.kind == 4 ? 0.62f : 0.76f)) * it.sizeVar;
        int dh = std::max(2, static_cast<int>(heightM * it.scale));
        if (dh > screenH * 2) continue;
        int dw = std::max(2, static_cast<int>(dh * (static_cast<float>(it.w) / std::max(1, it.h))));
        float fog = smoothstep(55.0f, kDrawDist, it.depth);
        uint8_t a = static_cast<uint8_t>(std::clamp(1.0f - fog * 0.88f, 0.0f, 1.0f) * 255.0f);

        int baseX = static_cast<int>(it.sx);
        int baseY = static_cast<int>(it.sy) + std::max(1, static_cast<int>(0.04f * it.scale));

        // Grounded soft directional contact shadow anchoring EVERY original sprite to the meadow
        if (assets.softShadowTex && dw >= 6) {
            int shW = static_cast<int>(dw * (isStone ? 1.48f : 1.15f));
            int shH = std::max(3, static_cast<int>(shW * 0.30f));
            int shOff = static_cast<int>(shW * (isStone ? 0.22f : 0.14f));
            SDL_Rect sd{ baseX - shW / 2 + shOff, baseY - shH / 2, shW, shH };
            uint8_t sa = static_cast<uint8_t>(std::clamp((1.0f - fog * 0.90f) * (isStone ? 145.0f : 105.0f), 0.0f, 155.0f));
            drawTex(renderer, assets.softShadowTex, nullptr, &sd, 22, 18, 12, sa);
        }

        // Gentle sea-breeze sway for flowers & grass tufts (stones stay anchored)
        auto& f = sdl();
        if (!isStone && f.renderGeometry && dh >= 10) {
            float sway = std::sin(state.timeSec * 2.15f + it.worldPhase) * (dh * 0.075f);
            float x0 = static_cast<float>(baseX - dw / 2);
            float x1 = x0 + static_cast<float>(dw);
            float y0 = static_cast<float>(baseY - dh);
            float y1 = static_cast<float>(baseY);
            SDL_Color tint{ 255, 246, 232, a };
            SDL_Vertex v[4] = {
                { { x0 + sway, y0 }, tint, { 0.0f, 0.0f } },
                { { x1 + sway, y0 }, tint, { 1.0f, 0.0f } },
                { { x1,        y1 }, tint, { 1.0f, 1.0f } },
                { { x0,        y1 }, tint, { 0.0f, 1.0f } }
            };
            int idx[6] = { 0, 1, 2, 0, 2, 3 };
            f.renderGeometry(renderer, it.tex, v, 4, idx, 6);
        } else {
            SDL_Rect dst{ baseX - dw / 2, baseY - dh, dw, dh };
            drawTex(renderer, it.tex, nullptr, &dst, 255, 246, 232, a);
        }
    }
}

void FPRenderer::renderAnimals(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                               float horizonY, float focal, int screenW, int screenH, bool behindBoulder) {
    if (!state.animals || state.animals->empty()) return;
    auto& f = sdl();
    if (!f.renderGeometry) return;
    (void)screenH;

    const float sy = std::sin(state.yaw);
    const float cy = std::cos(state.yaw);
    Vec3f fwdFlat = { sy, 0.0f, cy };
    Vec3f right   = { cy, 0.0f, -sy };
    float boulderFwd = Vec3f::dot(state.boulderPos - state.camPos, fwdFlat);

    std::vector<SDL_Vertex> verts;
    std::vector<int> idxs;
    verts.reserve(1024);
    idxs.reserve(1536);

    auto pushTri = [&](const Vec3f& a, const Vec3f& b, const Vec3f& c, const ColorF& col) {
        ClipVertex inV[3];
        Vec3f pts[3] = { a, b, c };
        bool any = false;
        for (int i = 0; i < 3; ++i) {
            Vec3f d = pts[i] - state.camPos;
            inV[i].cam = { Vec3f::dot(d, right), d.y, Vec3f::dot(d, fwdFlat) };
            inV[i].r = col.r; inV[i].g = col.g; inV[i].b = col.b; inV[i].a = col.a;
            if (inV[i].cam.z >= kNearPlane) any = true;
        }
        if (!any) return;
        ClipVertex clipped[8];
        int cnt = clipPolyNear(inV, 3, clipped, kNearPlane);
        if (cnt < 3) return;
        int base = static_cast<int>(verts.size());
        for (int i = 0; i < cnt; ++i) {
            float invZ = 1.0f / std::max(kNearPlane, clipped[i].cam.z);
            SDL_Vertex sv;
            sv.position = { screenW * 0.5f + clipped[i].cam.x * invZ * focal, horizonY - clipped[i].cam.y * invZ * focal };
            sv.color = ColorF(clipped[i].r, clipped[i].g, clipped[i].b, clipped[i].a).toSDL();
            sv.tex_coord = { 0.0f, 0.0f };
            verts.push_back(sv);
        }
        for (int i = 1; i + 1 < cnt; ++i) {
            idxs.push_back(base); idxs.push_back(base + i); idxs.push_back(base + i + 1);
        }
    };

    auto pushQuad = [&](const Vec3f& a, const Vec3f& b, const Vec3f& c, const Vec3f& d, const ColorF& col) {
        pushTri(a, b, c, col);
        pushTri(a, c, d, col);
    };

    // Sort animals back-to-front so nearer rabbits & birds always draw cleanly in front
    std::vector<const AnimalRender*> sorted;
    sorted.reserve(state.animals->size());
    for (const auto& an : *state.animals) sorted.push_back(&an);
    std::sort(sorted.begin(), sorted.end(), [&](const AnimalRender* a, const AnimalRender* b) {
        return (a->pos - state.camPos).lengthSq() > (b->pos - state.camPos).lengthSq();
    });

    for (const auto* an : sorted) {
        float anFwd = Vec3f::dot(an->pos - state.camPos, fwdFlat);
        bool isBehind = (anFwd >= boulderFwd);
        if (behindBoulder != isBehind) continue;
        float dist = (an->pos - state.camPos).length();
        float maxD = (an->kind == AnimalKind::Deer || an->kind == AnimalKind::Fox) ? 88.0f : 64.0f;
        if (dist > maxD || dist < 0.6f) continue;

        float fog = smoothstep(maxD * 0.52f, maxD, dist);
        float alpha = 1.0f - fog;
        float groundY = plateauY(an->pos.z);

        // Ground contact shadow beneath animal (scales gently by species & height above meadow)
        if (assets.softShadowTex && an->heightOffGround < 4.5f) {
            Proj2D sp;
            if (projectWorld3D(an->pos.x, groundY, an->pos.z, state, horizonY, focal, screenW, sp)) {
                float hShrink = std::clamp(1.0f - an->heightOffGround * 0.18f, 0.22f, 1.0f);
                float baseW = 0.36f;
                if (an->kind == AnimalKind::Rabbit) baseW = 0.68f;
                else if (an->kind == AnimalKind::Fox) baseW = 1.15f;
                else if (an->kind == AnimalKind::Deer) baseW = 1.55f;
                else if (an->kind == AnimalKind::Butterfly) baseW = 0.26f;
                baseW *= hShrink;
                int sw = std::max(3, static_cast<int>(baseW * sp.scale));
                int sh = std::max(2, static_cast<int>(sw * 0.30f));
                SDL_Rect sd{ static_cast<int>(sp.sx) - sw / 2, static_cast<int>(sp.sy) - sh / 2, sw, sh };
                uint8_t sa = static_cast<uint8_t>(std::clamp(alpha * hShrink * 135.0f, 0.0f, 150.0f));
                drawTex(renderer, assets.softShadowTex, nullptr, &sd, 20, 16, 12, sa);
            }
        }

        Vec3f aFwd = { std::sin(an->yaw), 0.0f, std::cos(an->yaw) };
        Vec3f aSide = { std::cos(an->yaw), 0.0f, -std::sin(an->yaw) };
        Vec3f up = { 0.0f, 1.0f, 0.0f };
        Vec3f p = an->pos;

        if (an->kind == AnimalKind::Rabbit) {
            // Cute stylized hopping meadow rabbit (plump body, fluffy white tail, tall ears, dark eye)
            ColorF furLight, furShade;
            switch (an->colorVar % 3) {
                case 0: furLight = ColorF::fromByte(246, 238, 222); furShade = ColorF::fromByte(208, 196, 178); break;
                case 1: furLight = ColorF::fromByte(218, 172, 126); furShade = ColorF::fromByte(174, 130, 92);  break;
                default: furLight = ColorF::fromByte(198, 200, 202); furShade = ColorF::fromByte(156, 160, 166); break;
            }
            furLight.a = alpha; furShade.a = alpha;
            ColorF tailCol(0.99f, 0.98f, 0.95f, alpha);
            ColorF earPink(0.93f, 0.66f, 0.66f, alpha);
            ColorF eyeCol(0.14f, 0.12f, 0.16f, alpha);

            float hopStretch = an->fleeing ? (0.06f * std::sin(an->animPhase)) : 0.0f;
            float earTilt = an->fleeing ? -0.34f : (0.08f * std::sin(an->animPhase * 0.7f));

            // Plump body oriented facing aFwd (cross-billboard + 3D width so readable from all angles!)
            Vec3f bBack  = p - aFwd * (0.28f + hopStretch) + up * 0.20f;
            Vec3f bFront = p + aFwd * (0.24f + hopStretch) + up * 0.24f;
            Vec3f bTop   = p + up * 0.42f;
            Vec3f bBot   = p + up * 0.04f;
            float hw = 0.16f;
            // Side & top body facets
            pushQuad(bBack - aSide * hw, bTop - aSide * hw, bFront - aSide * hw, bBot - aSide * hw, furLight);
            pushQuad(bBack + aSide * hw, bBot + aSide * hw, bFront + aSide * hw, bTop + aSide * hw, furShade);
            pushQuad(bBack - aSide * hw, bBack + aSide * hw, bTop + aSide * hw, bTop - aSide * hw, furLight);
            pushQuad(bTop - aSide * hw, bTop + aSide * hw, bFront + aSide * hw, bFront - aSide * hw, furLight);
            pushQuad(bBack - aSide * hw, bFront - aSide * hw, bFront + aSide * hw, bBack + aSide * hw, furShade);

            // Round fluffy white bobtail
            Vec3f tC = bBack - aFwd * 0.07f + up * 0.02f;
            pushTri(tC + up * 0.11f, tC - aSide * 0.11f - up * 0.04f, tC + aSide * 0.11f - up * 0.04f, tailCol);
            pushTri(tC - aFwd * 0.08f, tC - aSide * 0.09f + up * 0.07f, tC + aSide * 0.09f + up * 0.07f, tailCol);

            // Cute head + nose + two expressive tall ears
            Vec3f hC = bFront + aFwd * 0.10f + up * 0.14f;
            pushTri(hC + aFwd * 0.16f - up * 0.04f, hC - aFwd * 0.08f + up * 0.12f, hC - aFwd * 0.08f - up * 0.10f, furLight);
            pushTri(hC + aFwd * 0.16f - up * 0.04f, hC - aSide * 0.11f + up * 0.04f, hC + aSide * 0.11f + up * 0.04f, furLight);
            pushTri(hC + aFwd * 0.16f - up * 0.04f, hC + aSide * 0.11f - up * 0.06f, hC - aSide * 0.11f - up * 0.06f, furShade);

            // Two tall rabbit ears (swept back when fleeing!)
            for (int e = -1; e <= 1; e += 2) {
                Vec3f eBase = hC + aSide * (e * 0.065f) + up * 0.10f;
                Vec3f eTip  = eBase + up * 0.28f + aFwd * (earTilt * 0.30f) + aSide * (e * 0.03f);
                pushTri(eBase - aSide * 0.035f, eBase + aSide * 0.035f, eTip, furLight);
                pushTri(eBase + aFwd * 0.015f - aSide * 0.02f, eBase + aFwd * 0.015f + aSide * 0.02f, eTip - up * 0.03f, earPink);
            }
            // Tiny dark eye dot on head side
            Vec3f eyeP = hC + aFwd * 0.06f + up * 0.02f;
            pushTri(eyeP + aSide * 0.09f + up * 0.03f, eyeP + aSide * 0.09f - up * 0.01f, eyeP + aSide * 0.09f + aFwd * 0.04f, eyeCol);
            pushTri(eyeP - aSide * 0.09f + up * 0.03f, eyeP - aSide * 0.09f + aFwd * 0.04f, eyeP - aSide * 0.09f - up * 0.01f, eyeCol);
        } else if (an->kind == AnimalKind::Fox) {
            // Adorable sculpted red & cream fox (plump rounded chest, bushy curved white-tipped tail, tapered legs)
            ColorF furMain = (an->colorVar == 0)
                ? ColorF::fromByte(234, 118, 52, 255)
                : ColorF::fromByte(216, 134, 74, 255);
            ColorF furDark = (an->colorVar == 0)
                ? ColorF::fromByte(186, 84, 42, 255)
                : ColorF::fromByte(168, 94, 52, 255);
            furMain.a = alpha; furDark.a = alpha;
            ColorF cream(1.00f, 0.96f, 0.88f, alpha);
            ColorF dark(0.20f, 0.14f, 0.16f, alpha);

            float stride = std::sin(an->animPhase) * (an->fleeing ? 0.18f : 0.08f);
            float wag = std::sin(an->animPhase * 0.8f) * 0.14f;
            Vec3f hip  = p - aFwd * 0.30f + up * 0.30f;
            Vec3f shld = p + aFwd * 0.28f + up * 0.34f;
            Vec3f top  = p + up * 0.48f;
            Vec3f bot  = p + up * 0.19f;
            float hw = 0.18f;
            // Rounded plush body facets
            pushQuad(hip - aSide * hw, top - aFwd * 0.22f - aSide * hw * 0.8f, top + aFwd * 0.22f - aSide * hw * 0.8f, shld - aSide * hw, furMain);
            pushQuad(hip + aSide * hw, shld + aSide * hw, top + aFwd * 0.22f + aSide * hw * 0.8f, top - aFwd * 0.22f + aSide * hw * 0.8f, furDark);
            pushQuad(top - aFwd * 0.22f - aSide * hw * 0.8f, top - aFwd * 0.22f + aSide * hw * 0.8f, top + aFwd * 0.22f + aSide * hw * 0.8f, top + aFwd * 0.22f - aSide * hw * 0.8f, furMain);
            pushQuad(hip - aSide * hw, shld - aSide * hw, bot + aFwd * 0.20f + aSide * hw * 0.7f, bot - aFwd * 0.20f - aSide * hw * 0.7f, cream);
            pushQuad(hip + aSide * hw, bot - aFwd * 0.20f + aSide * hw * 0.7f, bot + aFwd * 0.20f + aSide * hw * 0.7f, shld + aSide * hw, cream);

            // Cute rounded fox head, fluffy cream cheeks, black nose & dark-tipped ears
            Vec3f hC = shld + aFwd * 0.16f + up * 0.18f;
            Vec3f nose = hC + aFwd * 0.28f - up * 0.04f;
            pushTri(nose, hC - aFwd * 0.08f + up * 0.15f, hC - aSide * 0.17f + up * 0.02f, furMain);
            pushTri(nose, hC + aSide * 0.17f + up * 0.02f, hC - aFwd * 0.08f + up * 0.15f, furMain);
            pushTri(nose, hC - aSide * 0.17f - up * 0.03f, hC + aSide * 0.17f - up * 0.03f, cream);
            pushTri(nose, nose - aFwd * 0.05f + up * 0.035f, nose - aFwd * 0.05f - aSide * 0.035f, dark);
            for (int e = -1; e <= 1; e += 2) {
                Vec3f eb = hC + aSide * (e * 0.09f) + up * 0.12f;
                pushTri(eb - aSide * 0.06f, eb + aSide * 0.06f, eb + up * 0.20f + aSide * (e * 0.03f), furMain);
                pushTri(eb + up * 0.10f - aSide * 0.035f, eb + up * 0.10f + aSide * 0.035f, eb + up * 0.22f + aSide * (e * 0.03f), dark);
            }
            // Fluffy curved bushy tail with bright white plume
            Vec3f t1 = hip - aFwd * 0.26f + up * 0.09f + aSide * (wag * 0.4f);
            Vec3f t2 = hip - aFwd * 0.56f + up * 0.22f + aSide * wag;
            pushTri(hip + up * 0.06f, t1 + up * 0.14f, t1 - up * 0.10f, furMain);
            pushTri(hip + up * 0.06f, t1 + aSide * 0.11f, t1 - aSide * 0.11f, furDark);
            pushTri(t1 + up * 0.14f, t2, t1 - up * 0.10f, cream);
            pushTri(t1 + aSide * 0.10f, t2, t1 - aSide * 0.10f, cream);
            // Cute tapered legs (proportionate, never spindly)
            for (int s = -1; s <= 1; s += 2) {
                Vec3f fl = shld + aSide * (s * 0.10f) - up * 0.04f;
                Vec3f bl = hip  + aSide * (s * 0.10f) - up * 0.02f;
                pushTri(fl - aFwd * 0.07f, fl + aFwd * 0.07f, p + aFwd * (0.28f + stride * s) + aSide * (s * 0.10f), dark);
                pushTri(bl - aFwd * 0.07f, bl + aFwd * 0.07f, p - aFwd * (0.28f + stride * s) + aSide * (s * 0.10f), dark);
            }
        } else if (an->kind == AnimalKind::Deer) {
            // Graceful sculpted coastal deer / fawn (rounded torso, arched neck, soft cream spots, tapered legs)
            ColorF coat = (an->colorVar == 0)
                ? ColorF::fromByte(206, 154, 102, 255)
                : ColorF::fromByte(188, 138, 94, 255);
            ColorF shade = ColorF::fromByte(162, 116, 78, 255);
            coat.a = alpha; shade.a = alpha;
            ColorF belly(0.99f, 0.96f, 0.89f, alpha);
            ColorF hoof(0.28f, 0.21f, 0.17f, alpha);

            float stride = std::sin(an->animPhase) * (an->fleeing ? 0.24f : 0.05f);
            Vec3f hip  = p - aFwd * 0.44f + up * 0.72f;
            Vec3f shld = p + aFwd * 0.40f + up * 0.76f;
            Vec3f top  = p + up * 0.98f;
            Vec3f bot  = p + up * 0.56f;
            float hw = 0.22f;
            // Plush contoured barrel body (no blocky box!)
            pushQuad(hip - aSide * hw, top - aFwd * 0.30f - aSide * hw * 0.78f, top + aFwd * 0.30f - aSide * hw * 0.78f, shld - aSide * hw, coat);
            pushQuad(hip + aSide * hw, shld + aSide * hw, top + aFwd * 0.30f + aSide * hw * 0.78f, top - aFwd * 0.30f + aSide * hw * 0.78f, shade);
            pushQuad(top - aFwd * 0.30f - aSide * hw * 0.78f, top - aFwd * 0.30f + aSide * hw * 0.78f, top + aFwd * 0.30f + aSide * hw * 0.78f, top + aFwd * 0.30f - aSide * hw * 0.78f, coat);
            pushQuad(hip - aSide * hw, shld - aSide * hw, bot + aFwd * 0.26f + aSide * hw * 0.72f, bot - aFwd * 0.26f - aSide * hw * 0.72f, belly);
            pushQuad(hip + aSide * hw, bot - aFwd * 0.26f + aSide * hw * 0.72f, bot + aFwd * 0.26f + aSide * hw * 0.72f, shld + aSide * hw, belly);
            // Soft sunlit cream fawn spots on flanks
            for (int s = -1; s <= 1; s += 2) {
                Vec3f sp1 = top - aFwd * 0.14f - up * 0.10f + aSide * (s * 0.205f);
                Vec3f sp2 = top + aFwd * 0.10f - up * 0.08f + aSide * (s * 0.205f);
                pushTri(sp1 + aFwd * 0.045f, sp1 - aFwd * 0.045f, sp1 + up * 0.055f, belly);
                pushTri(sp2 + aFwd * 0.040f, sp2 - aFwd * 0.040f, sp2 + up * 0.050f, belly);
            }

            // Soft arched neck, sculpted head, expressive ears & dark nose
            Vec3f neckTop = shld + aFwd * 0.20f + up * (an->fleeing ? 0.56f : 0.44f);
            Vec3f headTip = neckTop + aFwd * 0.30f - up * 0.06f;
            pushTri(shld + up * 0.16f - aSide * 0.11f, shld + up * 0.16f + aSide * 0.11f, neckTop, coat);
            pushTri(shld - up * 0.06f, shld + up * 0.16f, neckTop - aFwd * 0.08f, belly);
            pushTri(headTip, neckTop - aFwd * 0.08f + up * 0.14f, neckTop - aSide * 0.12f, coat);
            pushTri(headTip, neckTop + aSide * 0.12f, neckTop - aFwd * 0.08f + up * 0.14f, shade);
            pushTri(headTip, neckTop - aSide * 0.12f - up * 0.04f, neckTop + aSide * 0.12f - up * 0.04f, belly);
            pushTri(headTip, headTip - aFwd * 0.05f + up * 0.03f, headTip - aFwd * 0.05f - aSide * 0.03f, hoof);
            for (int e = -1; e <= 1; e += 2) {
                Vec3f eb = neckTop + aSide * (e * 0.09f) + up * 0.12f;
                pushTri(eb - aSide * 0.055f, eb + aSide * 0.055f, eb + up * 0.24f + aSide * (e * 0.11f), shade);
            }
            // Fluffy white tail (raised brightly when bounding away!)
            pushTri(hip + up * 0.16f - aSide * 0.09f, hip + up * 0.16f + aSide * 0.09f, hip - aFwd * 0.20f + up * (an->fleeing ? 0.38f : 0.04f), belly);
            // Tapered legs with warm dark hooves (grounded nicely to meadow)
            for (int s = -1; s <= 1; s += 2) {
                Vec3f fTop = shld + aSide * (s * 0.12f) - up * 0.10f;
                Vec3f bTop = hip  + aSide * (s * 0.12f) - up * 0.08f;
                Vec3f fMid = (fTop + (p + aFwd * (0.40f + stride * s) + aSide * (s * 0.12f))) * 0.5f;
                Vec3f bMid = (bTop + (p - aFwd * (0.44f + stride * s) + aSide * (s * 0.12f))) * 0.5f;
                Vec3f fBot = p + aFwd * (0.40f + stride * s) + aSide * (s * 0.12f);
                Vec3f bBot = p - aFwd * (0.44f + stride * s) + aSide * (s * 0.12f);
                pushTri(fTop - aFwd * 0.09f, fTop + aFwd * 0.09f, fMid, coat);
                pushTri(fMid - aFwd * 0.045f, fMid + aFwd * 0.045f, fBot, hoof);
                pushTri(bTop - aFwd * 0.10f, bTop + aFwd * 0.10f, bMid, shade);
                pushTri(bMid - aFwd * 0.045f, bMid + aFwd * 0.045f, bBot, hoof);
            }
        } else if (an->kind == AnimalKind::Butterfly) {
            // Vivid fluttering storybook butterfly dancing above the original wildflowers
            ColorF wingCol, accentCol;
            switch (an->colorVar % 4) {
                case 0: wingCol = ColorF::fromByte(255, 168, 48);  accentCol = ColorF::fromByte(255, 224, 118); break;
                case 1: wingCol = ColorF::fromByte(78, 198, 255);  accentCol = ColorF::fromByte(196, 240, 255); break;
                case 2: wingCol = ColorF::fromByte(255, 232, 82);  accentCol = ColorF::fromByte(255, 250, 196); break;
                default: wingCol = ColorF::fromByte(248, 148, 212); accentCol = ColorF::fromByte(255, 218, 240); break;
            }
            wingCol.a = alpha; accentCol.a = alpha;
            float flap = std::sin(an->animPhase);
            float wSpan = 0.20f * std::max(0.18f, std::abs(std::cos(an->animPhase * 0.5f)));
            float wLift = flap * 0.16f;
            Vec3f c = p;
            Vec3f lTip = c - aSide * wSpan + up * wLift;
            Vec3f rTip = c + aSide * wSpan + up * wLift;
            pushTri(c + aFwd * 0.10f, c - aFwd * 0.06f, lTip + aFwd * 0.07f, wingCol);
            pushTri(c - aFwd * 0.02f, c - aFwd * 0.13f, lTip - aFwd * 0.08f, accentCol);
            pushTri(c + aFwd * 0.10f, rTip + aFwd * 0.07f, c - aFwd * 0.06f, wingCol);
            pushTri(c - aFwd * 0.02f, rTip - aFwd * 0.08f, c - aFwd * 0.13f, accentCol);
        } else {
            // Cheerful little meadow songbird: pecks near road, flushes flapping into the sky when approached!
            ColorF bodyCol, wingCol;
            switch (an->colorVar % 3) {
                case 0: bodyCol = ColorF::fromByte(242, 198, 92);  wingCol = ColorF::fromByte(142, 108, 62);  break;
                case 1: bodyCol = ColorF::fromByte(226, 126, 94);  wingCol = ColorF::fromByte(102, 82, 74);   break;
                default: bodyCol = ColorF::fromByte(218, 198, 166); wingCol = ColorF::fromByte(116, 104, 92); break;
            }
            bodyCol.a = alpha; wingCol.a = alpha;
            ColorF bellyCol(0.97f, 0.94f, 0.87f, alpha);
            ColorF beakCol(0.26f, 0.22f, 0.26f, alpha);

            float peck = an->fleeing ? 0.0f : (std::max(0.0f, std::sin(an->animPhase)) * 0.09f);
            Vec3f bc = p + up * 0.14f;
            Vec3f nose = bc + aFwd * 0.20f - up * peck;
            Vec3f tail = bc - aFwd * 0.24f + up * 0.05f;
            pushTri(nose, bc + up * 0.11f, tail, bodyCol);
            pushTri(nose, tail, bc - up * 0.09f, bellyCol);
            // Tiny beak & tail fan
            pushTri(nose, nose + aFwd * 0.09f - up * 0.01f, nose + up * 0.04f, beakCol);
            pushTri(tail, tail - aFwd * 0.14f + aSide * 0.07f + up * 0.03f, tail - aFwd * 0.14f - aSide * 0.07f + up * 0.03f, beakCol);

            // Articulated flapping wings (wide dramatic beats when startled into flight!)
            float flapAmp = an->fleeing ? 0.28f : 0.03f;
            float lift = std::sin(an->animPhase * (an->fleeing ? 1.0f : 0.5f)) * flapAmp;
            float span = an->fleeing ? 0.42f : 0.12f;
            Vec3f lTip = bc - aSide * span + up * (0.08f + lift) - aFwd * 0.06f;
            Vec3f rTip = bc + aSide * span + up * (0.08f + lift) - aFwd * 0.06f;
            pushTri(bc + aFwd * 0.08f, bc - aFwd * 0.10f, lTip, wingCol);
            pushTri(bc + aFwd * 0.08f, rTip, bc - aFwd * 0.10f, wingCol);
        }
    }

    if (!verts.empty() && !idxs.empty()) {
        if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
        f.renderGeometry(renderer, nullptr, verts.data(), static_cast<int>(verts.size()),
                         idxs.data(), static_cast<int>(idxs.size()));
    }
}

void FPRenderer::renderSeagulls(SDL_Renderer* renderer, const FPState& state,
                                float horizonY, float focal, int screenW, int screenH) {
    auto& f = sdl();
    if (!f.renderGeometry) return;
    (void)screenH;

    const float sy = std::sin(state.yaw);
    const float cy = std::cos(state.yaw);
    Vec3f fwdFlat = { sy, 0.0f, cy };
    Vec3f right   = { cy, 0.0f, -sy };

    std::vector<SDL_Vertex> verts;
    std::vector<int> idxs;
    verts.reserve(512);
    idxs.reserve(768);

    auto pushTri = [&](const Vec3f& a, const Vec3f& b, const Vec3f& c, const ColorF& col) {
        ClipVertex inV[3];
        Vec3f pts[3] = { a, b, c };
        bool any = false;
        for (int i = 0; i < 3; ++i) {
            Vec3f d = pts[i] - state.camPos;
            inV[i].cam = { Vec3f::dot(d, right), d.y, Vec3f::dot(d, fwdFlat) };
            inV[i].r = col.r; inV[i].g = col.g; inV[i].b = col.b; inV[i].a = col.a;
            if (inV[i].cam.z >= kNearPlane) any = true;
        }
        if (!any) return;
        ClipVertex clipped[8];
        int cnt = clipPolyNear(inV, 3, clipped, kNearPlane);
        if (cnt < 3) return;
        int base = static_cast<int>(verts.size());
        for (int i = 0; i < cnt; ++i) {
            float invZ = 1.0f / std::max(kNearPlane, clipped[i].cam.z);
            SDL_Vertex sv;
            sv.position = { screenW * 0.5f + clipped[i].cam.x * invZ * focal, horizonY - clipped[i].cam.y * invZ * focal };
            sv.color = ColorF(clipped[i].r, clipped[i].g, clipped[i].b, clipped[i].a).toSDL();
            sv.tex_coord = { 0.0f, 0.0f };
            verts.push_back(sv);
        }
        for (int i = 1; i + 1 < cnt; ++i) {
            idxs.push_back(base); idxs.push_back(base + i); idxs.push_back(base + i + 1);
        }
    };

    // Articulated soaring 3D seagulls circling gracefully above slopes, ocean & rising road
    constexpr int kGulls = 18;
    for (int i = 0; i < kGulls; ++i) {
        float orbitR = 14.0f + hash2D(i, 7, 7001) * 32.0f;
        float speed  = (0.28f + hash2D(i, 19, 7013) * 0.22f) * ((i % 2 == 0) ? 1.0f : -1.0f);
        float ang    = state.timeSec * speed + hash2D(i, 31, 7027) * kTwoPi;
        float centerZOff = 18.0f + hash2D(i, 43, 7043) * 74.0f;
        float centerX = ((i % 3) - 1) * (12.0f + hash2D(i, 59, 7057) * 18.0f);

        float gx = centerX + std::cos(ang) * orbitR;
        float gz = state.camPos.z + centerZOff + std::sin(ang) * orbitR * 0.65f;
        float baseH = plateauY(gz) + 5.5f + hash2D(i, 71, 7069) * 16.0f;
        float gy = baseH + std::sin(state.timeSec * 0.9f + i * 1.4f) * 1.4f;

        Vec3f gPos = { gx, gy, gz };
        float dist = (gPos - state.camPos).length();
        if (dist > 140.0f || dist < 3.0f) continue;

        Vec3f vel = { -std::sin(ang) * orbitR * speed, 0.0f, std::cos(ang) * orbitR * 0.65f * speed };
        Vec3f gFwd = vel.normalized();
        Vec3f gSide = Vec3f::cross(Vec3f(0, 1, 0), gFwd).normalized();
        Vec3f gUp = { 0.0f, 1.0f, 0.0f };
        float bank = (speed > 0.0f ? -0.22f : 0.22f);
        Vec3f wingR = (gSide * std::cos(bank) + gUp * std::sin(bank)).normalized();
        Vec3f wingU = Vec3f::cross(gFwd, wingR).normalized();

        float glideCycle = std::sin(state.timeSec * 0.55f + i * 2.3f);
        float flapAmp = (glideCycle > 0.1f) ? 0.52f : 0.08f;
        float flapPh = state.timeSec * (5.2f + (i % 4) * 0.65f) + i * 1.7f;
        float innerLift = 0.22f + std::sin(flapPh) * flapAmp;
        float outerLift = -0.10f + std::sin(flapPh - 0.7f) * (flapAmp * 1.45f);

        float scale = 0.85f + hash2D(i, 83, 7079) * 0.45f;
        float spanIn = 0.78f * scale;
        float spanOut = 1.55f * scale;

        Vec3f nose = gPos + gFwd * (0.48f * scale);
        Vec3f tail = gPos - gFwd * (0.46f * scale);
        Vec3f lElbow = gPos - wingR * spanIn + wingU * (innerLift * scale);
        Vec3f rElbow = gPos + wingR * spanIn + wingU * (innerLift * scale);
        Vec3f lTip = gPos - wingR * spanOut + wingU * ((innerLift + outerLift) * scale) - gFwd * (0.28f * scale);
        Vec3f rTip = gPos + wingR * spanOut + wingU * ((innerLift + outerLift) * scale) - gFwd * (0.28f * scale);

        float fog = smoothstep(55.0f, 138.0f, dist);
        float alpha = (1.0f - fog) * 0.96f;
        ColorF bodyW(0.98f, 0.96f, 0.91f, alpha);
        ColorF shadeW(0.82f, 0.83f, 0.83f, alpha);
        ColorF tipCol(0.28f, 0.29f, 0.30f, alpha);

        pushTri(nose, tail, lElbow, bodyW);
        pushTri(nose, rElbow, tail, shadeW);
        Vec3f lBack = lElbow - gFwd * (0.22f * scale);
        Vec3f rBack = rElbow - gFwd * (0.22f * scale);
        pushTri(lElbow, lBack, lTip, tipCol);
        pushTri(rElbow, rTip, rBack, tipCol);
    }

    if (!verts.empty() && !idxs.empty()) {
        if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
        f.renderGeometry(renderer, nullptr, verts.data(), static_cast<int>(verts.size()),
                         idxs.data(), static_cast<int>(idxs.size()));
    }
}

// Smoothly round 3D cube-sphere boulder (SUB = 14) with subtle natural stone texture,
// Blinn-Phong sunlight specular, Fresnel sky rim, sand bounce, and waterline-clipped ocean submersion.
void FPRenderer::renderBoulder3D(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                                 float horizonY, float focal, const Vec3f& sunDir,
                                 int screenW, int screenH, BoulderPass pass) {
    auto& f = sdl();
    if (!f.renderGeometry || !assets.boulderTex) return;
    (void)screenH;

    const float sy = std::sin(state.yaw);
    const float cy = std::cos(state.yaw);
    Vec3f fwdFlat = { sy, 0.0f, cy };
    Vec3f right   = { cy, 0.0f, -sy };
    const float waterY = -kSeaDropM;
    const bool drawAboveWater = (pass != BoulderPass::Submerged);
    const bool drawSubmerged = (pass == BoulderPass::Submerged);
    const bool clipWater = (pass != BoulderPass::Full);

    auto clipPolyWaterY = [](const ClipVertex* inVerts, int inCount, ClipVertex* outVerts,
                             float planeY, bool keepAbove) -> int {
        int outCount = 0;
        if (inCount < 3) return 0;
        ClipVertex prev = inVerts[inCount - 1];
        bool prevIn = keepAbove ? (prev.cam.y >= planeY) : (prev.cam.y <= planeY);
        for (int i = 0; i < inCount; ++i) {
            ClipVertex cur = inVerts[i];
            bool curIn = keepAbove ? (cur.cam.y >= planeY) : (cur.cam.y <= planeY);
            if (curIn != prevIn) {
                float denom = cur.cam.y - prev.cam.y;
                float t = (std::abs(denom) > 1e-6f) ? ((planeY - prev.cam.y) / denom) : 0.0f;
                ClipVertex hit = ClipVertex::lerp(prev, cur, std::clamp(t, 0.0f, 1.0f));
                hit.cam.y = planeY;
                outVerts[outCount++] = hit;
            }
            if (curIn) outVerts[outCount++] = cur;
            prev = cur;
            prevIn = curIn;
        }
        return outCount;
    };

    // Ground/slope shadow hugs the exact terrain surface and fades cleanly before entering the ocean
    if (drawAboveWater && !state.boulderFalling) {
        float waterClear = smoothstep(waterY + state.boulderRadius * 0.65f,
                                      waterY + state.boulderRadius * 1.15f, state.boulderPos.y);
        if (waterClear > 0.02f) {
            Proj2D shPr;
            float shX = state.boulderPos.x - sunDir.x * 0.78f;
            float shZ = state.boulderPos.z - sunDir.z * 0.44f;
            float shY = terrainY(shX, shZ);
            if (assets.softShadowTex &&
                projectWorld3D(shX, shY, shZ, state, horizonY, focal, screenW, shPr)) {
                int shW = std::max(18, static_cast<int>(state.boulderRadius * 3.55f * shPr.scale));
                int shH = std::max(8, static_cast<int>(shW * 0.28f));
                SDL_Rect dst{ static_cast<int>(shPr.sx) - shW / 2, static_cast<int>(shPr.sy) - shH / 2 + 2, shW, shH };
                drawTex(renderer, assets.softShadowTex, nullptr, &dst, 22, 28, 36, static_cast<uint8_t>(175.0f * waterClear));
            }

            Proj2D aoPr;
            float groundY = terrainY(state.boulderPos.x, state.boulderPos.z);
            if (assets.softShadowTex &&
                projectWorld3D(state.boulderPos.x, groundY, state.boulderPos.z, state, horizonY, focal, screenW, aoPr)) {
                int aoW = std::max(12, static_cast<int>(state.boulderRadius * 2.25f * aoPr.scale));
                int aoH = std::max(6, static_cast<int>(aoW * 0.23f));
                SDL_Rect dst{ static_cast<int>(aoPr.sx) - aoW / 2, static_cast<int>(aoPr.sy) - aoH / 2 + 2, aoW, aoH };
                drawTex(renderer, assets.softShadowTex, nullptr, &dst, 12, 15, 19, static_cast<uint8_t>(215.0f * waterClear));
            }
        }
    }

    // Helper drawing either the back or front half of the ocean splash ring + collar so it genuinely wraps around the sinking boulder!
    float boulderCenterDistSq = (Vec3f(state.boulderPos.x, waterY, state.boulderPos.z) - state.camPos).lengthSq();
    auto drawSplashHalf = [&](bool frontHalf) {
        if (!drawAboveWater || state.boulderSplashAge < 0.0f || state.boulderSplashAge >= 1.85f || !f.renderGeometry) return;
        std::vector<SDL_Vertex> spV;
        std::vector<int> spI;
        auto pushSpTri = [&](const Vec3f& a, const Vec3f& b, const Vec3f& c, const ColorF& col) {
            ClipVertex inV[3];
            Vec3f pts[3] = { a, b, c };
            bool any = false;
            for (int i = 0; i < 3; ++i) {
                Vec3f d = pts[i] - state.camPos;
                inV[i].cam = { Vec3f::dot(d, right), d.y, Vec3f::dot(d, fwdFlat) };
                inV[i].r = col.r; inV[i].g = col.g; inV[i].b = col.b; inV[i].a = col.a;
                if (inV[i].cam.z >= kNearPlane) any = true;
            }
            if (!any) return;
            ClipVertex clipped[8];
            int cnt = clipPolyNear(inV, 3, clipped, kNearPlane);
            if (cnt < 3) return;
            int base = static_cast<int>(spV.size());
            for (int i = 0; i < cnt; ++i) {
                float invZ = 1.0f / std::max(kNearPlane, clipped[i].cam.z);
                SDL_Vertex sv;
                sv.position = { screenW * 0.5f + clipped[i].cam.x * invZ * focal, horizonY - clipped[i].cam.y * invZ * focal };
                sv.color = ColorF(clipped[i].r, clipped[i].g, clipped[i].b, clipped[i].a).toSDL();
                sv.tex_coord = { 0.0f, 0.0f };
                spV.push_back(sv);
            }
            for (int i = 1; i + 1 < cnt; ++i) {
                spI.push_back(base); spI.push_back(base + i); spI.push_back(base + i + 1);
            }
        };

        float age = state.boulderSplashAge;
        float rf = std::min(1.0f, age / 1.55f);
        float aFade = 1.0f - rf;
        Vec3f sc = { state.boulderPos.x, waterY + 0.05f, state.boulderPos.z };
        ColorF ringC(0.98f, 0.99f, 1.0f, aFade * 0.95f);
        float inR = 0.8f + rf * 5.2f;
        float outR = 1.8f + rf * 6.8f;
        constexpr int kSegs = 20;
        for (int s = 0; s < kSegs; ++s) {
            float a0 = static_cast<float>(s) * (kTwoPi / kSegs);
            float a1 = static_cast<float>(s + 1) * (kTwoPi / kSegs);
            float aMid = 0.5f * (a0 + a1);
            Vec3f midPt = { sc.x + std::cos(aMid) * (0.5f * (inR + outR)), sc.y, sc.z + std::sin(aMid) * (0.5f * (inR + outR)) };
            bool isFront = ((midPt - state.camPos).lengthSq() <= boulderCenterDistSq);
            if (isFront != frontHalf) continue;
            Vec3f i0 = { sc.x + std::cos(a0) * inR, sc.y, sc.z + std::sin(a0) * inR };
            Vec3f o0 = { sc.x + std::cos(a0) * outR, sc.y, sc.z + std::sin(a0) * outR };
            Vec3f o1 = { sc.x + std::cos(a1) * outR, sc.y, sc.z + std::sin(a1) * outR };
            Vec3f i1 = { sc.x + std::cos(a1) * inR, sc.y, sc.z + std::sin(a1) * inR };
            pushSpTri(i0, o0, o1, ringC);
            pushSpTri(i0, o1, i1, ringC);
        }

        // Tight white foam collar clinging precisely to the circular waterline of the sinking boulder
        float dyW = state.boulderPos.y - waterY;
        if (std::abs(dyW) < state.boulderRadius) {
            float crossR = std::sqrt(std::max(0.01f, state.boulderRadius * state.boulderRadius - dyW * dyW));
            ColorF colC(0.99f, 1.0f, 1.0f, std::min(0.92f, 0.55f + aFade * 0.40f));
            float cIn = std::max(0.08f, crossR - 0.14f);
            float cOut = crossR + 0.48f;
            for (int s = 0; s < kSegs; ++s) {
                float a0 = static_cast<float>(s) * (kTwoPi / kSegs);
                float a1 = static_cast<float>(s + 1) * (kTwoPi / kSegs);
                float aMid = 0.5f * (a0 + a1);
                Vec3f midPt = { sc.x + std::cos(aMid) * crossR, sc.y + 0.02f, sc.z + std::sin(aMid) * crossR };
                bool isFront = ((midPt - state.camPos).lengthSq() <= boulderCenterDistSq);
                if (isFront != frontHalf) continue;
                Vec3f i0 = { sc.x + std::cos(a0) * cIn,  sc.y + 0.02f, sc.z + std::sin(a0) * cIn };
                Vec3f o0 = { sc.x + std::cos(a0) * cOut, sc.y + 0.02f, sc.z + std::sin(a0) * cOut };
                Vec3f o1 = { sc.x + std::cos(a1) * cOut, sc.y + 0.02f, sc.z + std::sin(a1) * cOut };
                Vec3f i1 = { sc.x + std::cos(a1) * cIn,  sc.y + 0.02f, sc.z + std::sin(a1) * cIn };
                pushSpTri(i0, o0, o1, colC);
                pushSpTri(i0, o1, i1, colC);
            }
        }

        // Splash droplets fly up in front of the sinking cap
        if (frontHalf && age < 1.15f) {
            float df = 1.0f - age / 1.15f;
            ColorF dropC(0.98f, 1.0f, 1.0f, df * 0.95f);
            for (int d = 0; d < 14; ++d) {
                float ang = hash2D(d, 7, 9403) * kTwoPi;
                float spd = 2.8f + hash2D(d, 13, 9419) * 3.8f;
                float vy0 = 5.5f + hash2D(d, 23, 9431) * 4.2f;
                float dy = vy0 * age - 6.8f * age * age;
                if (dy < 0.0f) continue;
                Vec3f dp = sc + Vec3f(std::cos(ang) * spd * age, dy, std::sin(ang) * spd * age);
                float sz = 0.28f + df * 0.22f;
                pushSpTri(dp + Vec3f(0, sz, 0), dp + Vec3f(-sz, -sz * 0.6f, 0), dp + Vec3f(sz, -sz * 0.6f, 0), dropC);
            }
        }

        if (!spV.empty() && !spI.empty()) {
            if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
            f.renderGeometry(renderer, nullptr, spV.data(), static_cast<int>(spV.size()),
                             spI.data(), static_cast<int>(spI.size()));
        }
    };

    drawSplashHalf(false); // Back half of splash foam sits behind the boulder

    Vec3f bPos = state.boulderPos;
    float fwdDist = Vec3f::dot(bPos - state.camPos, fwdFlat);
    if (fwdDist < -state.boulderRadius * 1.5f) return;

    auto toCamHorizon = [&](const Vec3f& p) -> Vec3f {
        Vec3f d = p - state.camPos;
        return { Vec3f::dot(d, right), d.y, Vec3f::dot(d, fwdFlat) };
    };
    auto projectHorizon = [&](const Vec3f& c) -> PointF {
        float invZ = 1.0f / std::max(kNearPlane, c.z);
        return {
            screenW * 0.5f + c.x * invZ * focal,
            horizonY - c.y * invZ * focal
        };
    };

    constexpr int SUB = 14;
    const ColorF warmSun(1.32f, 1.10f, 0.82f, 1.0f);   // Golden-hour rim & kiss light
    const ColorF keyFill(1.18f, 1.10f, 0.98f, 1.0f);   // Luminous warm front-left studio key
    const ColorF skyFill(0.76f, 0.86f, 1.04f, 1.0f);   // Soft airy periwinkle Disney shadow bounce
    const ColorF skyRim(1.04f, 0.90f, 0.66f, 1.0f);    // Golden backlight rim crescent
    const ColorF sandBnc(1.08f, 0.86f, 0.60f, 1.0f);   // Warm ground bounce
    const ColorF haze = ColorF::fromByte(234, 224, 212);
    const Vec3f keyDir = Vec3f(-0.62f, 0.44f, -0.65f).normalized();

    struct Tri {
        Vec3f v[3];
        float u[3];
        float vv[3];
        ColorF c[3];
        float depth;
    };
    std::vector<Tri> tris;
    tris.reserve(6 * SUB * SUB * 2);

    // Very subtle natural surface ripple so the boulder reads as cleanly ROUND stone
    auto bumpHeight = [](const Vec3f& u) -> float {
        return 0.008f * std::sin(u.x * 4.5f + u.y * 3.1f + u.z * 2.9f)
             + 0.005f * std::cos(u.x * 6.8f - u.y * 5.0f + u.z * 4.4f)
             + 0.003f * std::sin(u.x * 11.2f + u.y * 9.5f - u.z * 8.1f);
    };

    auto shadeVertex = [&](const Vec3f& posW, const Vec3f& n) -> ColorF {
        Vec3f viewDir = (state.camPos - posW).normalized();
        Vec3f halfDir = (keyDir + viewDir).normalized();

        // Luminous Pixar/Disney 3-point boulder shading: golden rim + warm wrap key + airy periwinkle shadow
        float keyNdl = std::max(0.0f, (Vec3f::dot(n, keyDir) + 0.30f) / 1.30f);
        float sunWrap = std::max(0.0f, (Vec3f::dot(n, sunDir) + 0.24f) / 1.24f);
        float rimWrap = std::max(0.0f, Vec3f::dot(n, sunDir) * 0.65f + 0.35f);
        float spec = std::pow(std::max(0.0f, Vec3f::dot(n, halfDir)), 18.0f) * 0.22f;
        float fresnel = std::pow(std::clamp(1.0f - std::max(0.0f, Vec3f::dot(n, viewDir)), 0.0f, 1.0f), 2.3f);
        float skyHemi = std::clamp(n.y * 0.26f + 0.56f, 0.34f, 0.84f);
        float bounce = std::max(0.0f, -n.y) * 0.28f;

        ColorF col(
            skyHemi * skyFill.r * 0.56f + keyFill.r * keyNdl * 0.56f + warmSun.r * sunWrap * 0.24f + skyRim.r * fresnel * rimWrap * 0.44f + sandBnc.r * bounce + spec,
            skyHemi * skyFill.g * 0.56f + keyFill.g * keyNdl * 0.55f + warmSun.g * sunWrap * 0.22f + skyRim.g * fresnel * rimWrap * 0.40f + sandBnc.g * bounce + spec * 0.94f,
            skyHemi * skyFill.b * 0.58f + keyFill.b * keyNdl * 0.50f + warmSun.b * sunWrap * 0.16f + skyRim.b * fresnel * rimWrap * 0.28f + sandBnc.b * bounce + spec * 0.80f,
            1.0f
        );
        float fog = smoothstep(46.0f, 145.0f, std::max(0.0f, fwdDist));
        return ColorF::lerp(col, haze, fog * 0.52f);
    };

    auto cubeSpherePt = [&](int face, float s, float t) -> Vec3f {
        Vec3f c;
        switch (face) {
            case 0: c = {  1.0f,  t, -s }; break;
            case 1: c = { -1.0f,  t,  s }; break;
            case 2: c = {  s,  1.0f, -t }; break;
            case 3: c = {  s, -1.0f,  t }; break;
            case 4: c = {  s,  t,  1.0f }; break;
            default: c = { -s, t, -1.0f }; break;
        }
        Vec3f u = c.normalized();
        return u * (state.boulderRadius * (1.0f + bumpHeight(u)));
    };

    // Perturbed sculpted stone normal capturing carved ridges & crevices
    auto cubeSphereNorm = [&](int face, float s, float t) -> Vec3f {
        const float e = 0.04f;
        Vec3f p0 = cubeSpherePt(face, s, t);
        Vec3f ps = cubeSpherePt(face, s + e, t) - p0;
        Vec3f pt = cubeSpherePt(face, s, t + e) - p0;
        Vec3f n = Vec3f::cross(ps, pt).normalized();
        if (Vec3f::dot(n, p0) < 0.0f) n = n * -1.0f;
        return n;
    };

    for (int face = 0; face < 6; ++face) {
        for (int iy = 0; iy < SUB; ++iy) {
            float v0 = static_cast<float>(iy) / SUB;
            float v1 = static_cast<float>(iy + 1) / SUB;
            float t0 = v0 * 2.0f - 1.0f;
            float t1 = v1 * 2.0f - 1.0f;
            for (int ix = 0; ix < SUB; ++ix) {
                float u0 = static_cast<float>(ix) / SUB;
                float u1 = static_cast<float>(ix + 1) / SUB;
                float s0 = u0 * 2.0f - 1.0f;
                float s1 = u1 * 2.0f - 1.0f;

                Vec3f r00 = rotateBoulder(cubeSpherePt(face, s0, t0), state.boulderRollX, state.boulderRollZ);
                Vec3f r10 = rotateBoulder(cubeSpherePt(face, s1, t0), state.boulderRollX, state.boulderRollZ);
                Vec3f r11 = rotateBoulder(cubeSpherePt(face, s1, t1), state.boulderRollX, state.boulderRollZ);
                Vec3f r01 = rotateBoulder(cubeSpherePt(face, s0, t1), state.boulderRollX, state.boulderRollZ);

                Vec3f w00 = bPos + r00, w10 = bPos + r10, w11 = bPos + r11, w01 = bPos + r01;
                Vec3f n00 = rotateBoulder(cubeSphereNorm(face, s0, t0), state.boulderRollX, state.boulderRollZ).normalized();
                Vec3f n10 = rotateBoulder(cubeSphereNorm(face, s1, t0), state.boulderRollX, state.boulderRollZ).normalized();
                Vec3f n11 = rotateBoulder(cubeSphereNorm(face, s1, t1), state.boulderRollX, state.boulderRollZ).normalized();
                Vec3f n01 = rotateBoulder(cubeSphereNorm(face, s0, t1), state.boulderRollX, state.boulderRollZ).normalized();

                auto addTri = [&](const Vec3f& va, const Vec3f& vb, const Vec3f& vc,
                                  const Vec3f& na, const Vec3f& nb, const Vec3f& nc,
                                  float ua, float ub, float uc, float vaT, float vbT, float vcT) {
                    Vec3f triN = Vec3f::cross(vb - va, vc - va).normalized();
                    Vec3f cent = (va + vb + vc) * 0.3333f;
                    if (Vec3f::dot(triN, cent - bPos) < 0.0f) triN = triN * -1.0f;
                    if (Vec3f::dot(triN, state.camPos - cent) <= 0.01f) return;
                    tris.push_back({ { va, vb, vc }, { ua, ub, uc }, { vaT, vbT, vcT },
                                     { shadeVertex(va, na), shadeVertex(vb, nb), shadeVertex(vc, nc) },
                                     (cent - state.camPos).lengthSq() });
                };
                addTri(w00, w10, w11, n00, n10, n11, u0, u1, u1, v0, v0, v1);
                addTri(w00, w11, w01, n00, n11, n01, u0, u1, u0, v0, v1, v1);
            }
        }
    }

    std::sort(tris.begin(), tris.end(), [](const Tri& a, const Tri& b) {
        return a.depth > b.depth;
    });

    std::vector<SDL_Vertex> verts;
    std::vector<int> indices;
    verts.reserve(tris.size() * 4);
    indices.reserve(tris.size() * 6);

    for (const auto& t : tris) {
        ClipVertex worldV[3];
        for (int i = 0; i < 3; ++i) {
            worldV[i].cam = t.v[i];
            worldV[i].u = t.u[i];
            worldV[i].v = t.vv[i];
            worldV[i].r = t.c[i].r;
            worldV[i].g = t.c[i].g;
            worldV[i].b = t.c[i].b;
            worldV[i].a = t.c[i].a;
        }

        // Exact world-space horizontal clip at water surface y = -kSeaDropM
        ClipVertex waterClipped[6];
        int wCnt = 3;
        if (clipWater) {
            wCnt = clipPolyWaterY(worldV, 3, waterClipped, waterY, !drawSubmerged);
            if (wCnt < 3) continue;
        } else {
            waterClipped[0] = worldV[0];
            waterClipped[1] = worldV[1];
            waterClipped[2] = worldV[2];
        }

        ClipVertex inV[6];
        bool any = false;
        for (int i = 0; i < wCnt; ++i) {
            if (drawSubmerged) {
                float depthUnder = std::max(0.0f, waterY - waterClipped[i].cam.y);
                float tintF = std::clamp(0.48f + depthUnder * 0.34f, 0.48f, 0.94f);
                ColorF waterTint(0.09f, 0.54f, 0.65f, 1.0f);
                inV[i].r = waterClipped[i].r + (waterTint.r - waterClipped[i].r) * tintF;
                inV[i].g = waterClipped[i].g + (waterTint.g - waterClipped[i].g) * tintF;
                inV[i].b = waterClipped[i].b + (waterTint.b - waterClipped[i].b) * tintF;
                inV[i].a = std::clamp(std::exp(-depthUnder * 1.15f) * 0.52f, 0.0f, 0.52f);
            } else {
                inV[i].r = waterClipped[i].r;
                inV[i].g = waterClipped[i].g;
                inV[i].b = waterClipped[i].b;
                inV[i].a = waterClipped[i].a;
            }
            inV[i].cam = toCamHorizon(waterClipped[i].cam);
            inV[i].u = waterClipped[i].u;
            inV[i].v = waterClipped[i].v;
            if (inV[i].cam.z >= kNearPlane) any = true;
        }
        if (!any) continue;
        ClipVertex clipped[10];
        int cnt = clipPolyNear(inV, wCnt, clipped, kNearPlane);
        if (cnt < 3) continue;
        int base = static_cast<int>(verts.size());
        for (int i = 0; i < cnt; ++i) {
            SDL_Vertex v;
            v.position = projectHorizon(clipped[i].cam);
            v.color = ColorF(clipped[i].r, clipped[i].g, clipped[i].b, clipped[i].a).toSDL();
            v.tex_coord = { clipped[i].u, clipped[i].v };
            verts.push_back(v);
        }
        for (int i = 1; i + 1 < cnt; ++i) {
            indices.push_back(base);
            indices.push_back(base + i);
            indices.push_back(base + i + 1);
        }
    }

    if (!verts.empty() && !indices.empty()) {
        if (f.setRenderDrawBlendMode) f.setRenderDrawBlendMode(renderer, 1);
        f.renderGeometry(renderer, assets.boulderTex, verts.data(), static_cast<int>(verts.size()),
                         indices.data(), static_cast<int>(indices.size()));
    }

    drawSplashHalf(true); // Front half of splash ring, waterline foam collar & droplets wrap cleanly around the stone!
}

void FPRenderer::renderHud(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                           int screenW, int screenH) {
    auto& rc = sense::RenderController::instance();
    const int cx = screenW / 2;
    const int cy = screenH / 2;

    if (!state.hasLost) {
        Color chCol = state.heaveFlash > 0.1f
            ? Color(255, 224, 120, 235)
            : state.boulderLocked
                ? Color(135, 226, 255, 230)
                : Color(40, 56, 66, state.mouseCaptured ? 150 : 70);
        fillRect2D(renderer, cx - 1, cy - 1, 3, 3, chCol);
        rc.drawLine(renderer, cx - 10, cy, cx - 4, cy, chCol);
        rc.drawLine(renderer, cx + 5, cy, cx + 11, cy, chCol);
        rc.drawLine(renderer, cx, cy - 10, cx, cy - 4, chCol);
        rc.drawLine(renderer, cx, cy + 5, cx, cy + 11, chCol);

        bool atEnd = state.summitReached && !state.endlessMode;
        if (!state.boulderFalling && !atEnd && (state.nearBoulder || state.boulderLocked) && !state.classicBalance && state.mouseCaptured) {
            std::string act = state.boulderLocked
                ? "LOCKED  [WASD/Mouse] Move Boulder  |  [RMB] Release"
                : state.boulderRollingBack
                    ? "ROLLING BACK  [W/LMB] Push  |  [RMB] Lock"
                    : "[W/LMB] Push & Heave  |  [RMB] Lock & Move";
            Point as = rc.getTextSize(act, 0.94f);
            int bx = cx - as.x / 2 - 14;
            int by = screenH - 58;
            fillRect2D(renderer, bx, by, as.x + 28, as.y + 8, Color(14, 24, 32, 134));
            rc.drawRect(renderer, Rect(bx, by, as.x + 28, as.y + 8),
                        state.boulderLocked ? Color(120, 224, 248, 125) : Color(245, 236, 212, 72));
            rc.drawText(renderer, act, cx - as.x / 2, by + 4, Color(252, 248, 238, 245), 0.94f, false);
        }
    }

    if (state.classicBalance && !state.hasLost && assets.balanceBarTex && assets.balanceArrowTex) {
        float uiScale = std::clamp(static_cast<float>(screenH) / 720.0f, 0.75f, 1.45f);
        int barW = static_cast<int>(assets.balanceBarW * 0.92f * uiScale);
        int barH = static_cast<int>(assets.balanceBarH * 0.92f * uiScale);
        int barX = cx - barW / 2;
        int barY = screenH - barH - static_cast<int>(64 * uiScale);
        SDL_Rect dstBar{ barX, barY, barW, barH };
        drawTex(renderer, assets.balanceBarTex, nullptr, &dstBar);

        float clampedBal = std::clamp(state.balance, -1.0f, 1.0f);
        int arrowW = static_cast<int>(38 * uiScale);
        int arrowH = static_cast<int>(24 * uiScale);
        int arrowCenterX = barX + barW / 2 + static_cast<int>(clampedBal * (barW * 0.44f));
        SDL_Rect dstArrow{ arrowCenterX - arrowW / 2, barY + barH - static_cast<int>(6 * uiScale), arrowW, arrowH };
        drawTex(renderer, assets.balanceArrowTex, nullptr, &dstArrow);
    }

    if (state.quoteTimer > 0.0f && !state.activeQuote.empty()) {
        float elapsed = state.quoteDuration - state.quoteTimer;
        float alpha = 1.0f;
        if (elapsed < 0.8f) alpha = elapsed / 0.8f;
        else if (state.quoteTimer < 1.2f) alpha = state.quoteTimer / 1.2f;
        alpha = std::clamp(alpha, 0.0f, 1.0f);

        float quoteScale = std::clamp(static_cast<float>(screenW) / 1080.0f, 1.05f, 1.42f);
        auto lines = wrapTextLines(state.activeQuote, quoteScale, static_cast<int>(screenW * 0.70f));
        int lineH = rc.getTextSize("Ay", quoteScale).y + 4;
        int maxW = 0;
        for (const auto& ln : lines) maxW = std::max(maxW, rc.getTextSize(ln, quoteScale).x);

        int padX = 28, padY = 12;
        int qY = static_cast<int>(screenH * 0.10f);
        int totalH = static_cast<int>(lines.size()) * lineH;
        Rect qr(cx - maxW / 2 - padX, qY - padY, maxW + padX * 2, totalH + padY * 2);
        fillRect2D(renderer, qr.x, qr.y, qr.w, qr.h, Color(14, 24, 34, static_cast<uint8_t>(124 * alpha)));
        rc.drawLine(renderer, qr.x + 18, qr.y, qr.x + qr.w - 18, qr.y, Color(250, 242, 222, static_cast<uint8_t>(92 * alpha)));
        rc.drawLine(renderer, qr.x + 18, qr.y + qr.h, qr.x + qr.w - 18, qr.y + qr.h, Color(250, 242, 222, static_cast<uint8_t>(92 * alpha)));

        int curY = qY;
        for (const auto& ln : lines) {
            Point sz = rc.getTextSize(ln, quoteScale);
            rc.drawText(renderer, ln, cx - sz.x / 2, curY,
                        Color(255, 252, 245, static_cast<uint8_t>(252 * alpha)), quoteScale, false);
            curY += lineH;
        }
    }

    if (state.showHud && !state.hasLost && !state.classicBalance && !state.boulderFalling) {
        int bw = 228, bh = 6;
        int bx = cx - bw / 2;
        int by = screenH - 22;
        float frac = std::clamp(state.stamina / 100.0f, 0.0f, 1.0f);
        Color col = state.winded ? Color(230, 96, 78) : (state.boulderLocked ? Color(108, 214, 242) : Color(244, 214, 148));
        fillRect2D(renderer, bx - 2, by - 2, bw + 4, bh + 4, Color(12, 22, 30, 128));
        rc.drawRect(renderer, Rect(bx - 2, by - 2, bw + 4, bh + 4), Color(245, 238, 220, 72));
        fillRect2D(renderer, bx, by, static_cast<int>(bw * frac), bh, col);
        if (frac > 0.02f) {
            fillRect2D(renderer, bx, by, static_cast<int>(bw * frac), 2, Color(255, 252, 240, 150));
        }
    }

    if (state.showHud) {
        int distM = std::max(0, state.gameY / 10);
        std::ostringstream ss;
        ss << distM;
        if (!state.endlessMode) ss << "/2500";
        ss << "m  |  " << static_cast<int>(std::round(state.slopeDeg)) << " deg";
        std::string line1 = ss.str();
        std::string line2 = "WASD  Mouse  LMB Push  RMB Lock  F6 2D";

        Point s1 = rc.getTextSize(line1, 0.98f);
        Point s2 = rc.getTextSize(line2, 0.90f);
        int bw = std::max(s1.x, s2.x) + 24;
        int bh = s1.y + s2.y + 18;
        int bx = 16, by = screenH - bh - 14;
        fillRect2D(renderer, bx, by, bw, bh, Color(14, 24, 34, 118));
        rc.drawRect(renderer, Rect(bx, by, bw, bh), Color(245, 238, 220, 62));
        rc.drawText(renderer, line1, bx + 12, by + 6, Color(255, 249, 236), 0.98f, false);
        rc.drawText(renderer, line2, bx + 12, by + s1.y + 10, Color(220, 230, 236, 220), 0.90f, false);
    }

    if (state.boulderFalling) {
        std::string t1 = "THE BOULDER FELL!";
        std::string t2 = "Restarting from the beginning...";
        Point p1 = rc.getTextSize(t1, 1.65f);
        Point p2 = rc.getTextSize(t2, 1.05f);
        int bw = std::max(p1.x, p2.x) + 46;
        int by = static_cast<int>(screenH * 0.28f);
        fillRect2D(renderer, cx - bw / 2, by - 12, bw, p1.y + p2.y + 32, Color(64, 18, 22, 185));
        rc.drawRect(renderer, Rect(cx - bw / 2, by - 12, bw, p1.y + p2.y + 32), Color(255, 200, 170, 130));
        rc.drawText(renderer, t1, cx - p1.x / 2, by, Color(255, 232, 210), 1.65f, false);
        rc.drawText(renderer, t2, cx - p2.x / 2, by + p1.y + 10, Color(252, 242, 234), 1.05f, false);
    } else if (state.hasLost) {
        fillRect2D(renderer, 0, 0, screenW, screenH, Color(110, 18, 18, 100));
        std::string t1 = "YOU LOST";
        std::string t2 = "Press R to restart";
        Point p1 = rc.getTextSize(t1, 1.85f);
        Point p2 = rc.getTextSize(t2, 1.1f);
        rc.drawText(renderer, t1, cx - p1.x / 2, cy - 30, Color(255, 238, 230), 1.85f, false);
        rc.drawText(renderer, t2, cx - p2.x / 2, cy + 16, Color(255, 244, 238), 1.1f, false);
    }
}

} // namespace sense::fp
