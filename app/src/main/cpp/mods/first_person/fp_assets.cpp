#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "fp_assets.hpp"
#include "fp_world.hpp"
#include <d3d9.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace sense::fp {

void SDLFuncs::init() {
    if (initialized) return;
    initialized = true;

    HMODULE hSdl = GetModuleHandleA("SDL2.dll");
    if (hSdl) {
        renderGeometry = reinterpret_cast<PFN_SDL_RenderGeometry>(GetProcAddress(hSdl, "SDL_RenderGeometry"));
        createTexture = reinterpret_cast<PFN_SDL_CreateTexture>(GetProcAddress(hSdl, "SDL_CreateTexture"));
        updateTexture = reinterpret_cast<PFN_SDL_UpdateTexture>(GetProcAddress(hSdl, "SDL_UpdateTexture"));
        destroyTexture = reinterpret_cast<PFN_SDL_DestroyTexture>(GetProcAddress(hSdl, "SDL_DestroyTexture"));
        setTextureColorMod = reinterpret_cast<PFN_SDL_SetTextureColorMod>(GetProcAddress(hSdl, "SDL_SetTextureColorMod"));
        setTextureAlphaMod = reinterpret_cast<PFN_SDL_SetTextureAlphaMod>(GetProcAddress(hSdl, "SDL_SetTextureAlphaMod"));
        setTextureBlendMode = reinterpret_cast<PFN_SDL_SetTextureBlendMode>(GetProcAddress(hSdl, "SDL_SetTextureBlendMode"));
        setRenderDrawBlendMode = reinterpret_cast<PFN_SDL_SetRenderDrawBlendMode>(GetProcAddress(hSdl, "SDL_SetRenderDrawBlendMode"));
        setRenderDrawColor = reinterpret_cast<PFN_SDL_SetRenderDrawColor>(GetProcAddress(hSdl, "SDL_SetRenderDrawColor"));
        renderFillRect = reinterpret_cast<PFN_SDL_RenderFillRect>(GetProcAddress(hSdl, "SDL_RenderFillRect"));
        renderCopy = reinterpret_cast<PFN_SDL_RenderCopy>(GetProcAddress(hSdl, "SDL_RenderCopy"));
        rwFromConstMem = reinterpret_cast<PFN_SDL_RWFromConstMem>(GetProcAddress(hSdl, "SDL_RWFromConstMem"));
        setRelativeMouseMode = reinterpret_cast<PFN_SDL_SetRelativeMouseMode>(GetProcAddress(hSdl, "SDL_SetRelativeMouseMode"));
        getKeyboardState = reinterpret_cast<PFN_SDL_GetKeyboardState>(GetProcAddress(hSdl, "SDL_GetKeyboardState"));
        getWindowFlags = reinterpret_cast<PFN_SDL_GetWindowFlags>(GetProcAddress(hSdl, "SDL_GetWindowFlags"));
        getRendererInfo = reinterpret_cast<PFN_SDL_GetRendererInfo>(GetProcAddress(hSdl, "SDL_GetRendererInfo"));
        renderFlush = reinterpret_cast<PFN_SDL_RenderFlush>(GetProcAddress(hSdl, "SDL_RenderFlush"));
        renderGetD3D9Device = reinterpret_cast<PFN_SDL_RenderGetD3D9Device>(GetProcAddress(hSdl, "SDL_RenderGetD3D9Device"));
        renderGetD3D11Device = reinterpret_cast<PFN_SDL_RenderGetD3D11Device>(GetProcAddress(hSdl, "SDL_RenderGetD3D11Device"));
    }

    HMODULE hImg = GetModuleHandleA("SDL2_image.dll");
    if (!hImg) hImg = LoadLibraryA("SDL2_image.dll");
    if (hImg) {
        imgLoadTextureRW = reinterpret_cast<PFN_IMG_LoadTexture_RW>(GetProcAddress(hImg, "IMG_LoadTexture_RW"));
    }
}

SDLFuncs& sdl() {
    static SDLFuncs f;
    f.init();
    return f;
}

static uint32_t readBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24)
         | (static_cast<uint32_t>(p[1]) << 16)
         | (static_cast<uint32_t>(p[2]) << 8)
         |  static_cast<uint32_t>(p[3]);
}

static uint32_t packARGB(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return (static_cast<uint32_t>(a) << 24)
         | (static_cast<uint32_t>(r) << 16)
         | (static_cast<uint32_t>(g) << 8)
         |  static_cast<uint32_t>(b);
}

static float tileableNoise(float x, float y, int periodX, int periodY, int seed) {
    int xi = static_cast<int>(std::floor(x));
    int yi = static_cast<int>(std::floor(y));
    float xf = x - static_cast<float>(xi);
    float yf = y - static_cast<float>(yi);

    auto wrap = [](int v, int p) {
        int m = v % p;
        return (m < 0) ? (m + p) : m;
    };

    float u = xf * xf * (3.0f - 2.0f * xf);
    float v = yf * yf * (3.0f - 2.0f * yf);

    int x0 = wrap(xi, periodX),     x1 = wrap(xi + 1, periodX);
    int y0 = wrap(yi, periodY),     y1 = wrap(yi + 1, periodY);

    float n00 = hash2D(x0, y0, seed);
    float n10 = hash2D(x1, y0, seed);
    float n01 = hash2D(x0, y1, seed);
    float n11 = hash2D(x1, y1, seed);

    float nx0 = n00 + (n10 - n00) * u;
    float nx1 = n01 + (n11 - n01) * u;
    return nx0 + (nx1 - nx0) * v;
}

static float tileableFbm(float u, float v, int baseFreq, int seed) {
    float sum = 0.0f;
    float amp = 0.5f;
    float norm = 0.0f;
    int freq = baseFreq;
    for (int oct = 0; oct < 4; ++oct) {
        sum += tileableNoise(u * freq, v * freq, freq, freq, seed + oct * 31) * amp;
        norm += amp;
        amp *= 0.5f;
        freq *= 2;
    }
    return (norm > 0.0f) ? (sum / norm) : 0.5f;
}

FPAssets::~FPAssets() {
    release();
}

void FPAssets::release() {
    auto& f = sdl();
    if (f.destroyTexture) {
        if (waterTex) f.destroyTexture(waterTex);
        if (cliffTex) f.destroyTexture(cliffTex);
        if (roadTex) f.destroyTexture(roadTex);
        if (balanceBarTex) f.destroyTexture(balanceBarTex);
        if (balanceArrowTex) f.destroyTexture(balanceArrowTex);
        if (boulderTex) f.destroyTexture(boulderTex);
        if (softShadowTex) f.destroyTexture(softShadowTex);
        for (auto& p : props) {
            if (p.tex) f.destroyTexture(p.tex);
        }
    }
    waterTex = nullptr;
    cliffTex = nullptr;
    roadTex = nullptr;
    balanceBarTex = nullptr;
    balanceArrowTex = nullptr;
    boulderTex = nullptr;
    softShadowTex = nullptr;
    for (auto& p : props) p = {};
    m_renderer = nullptr;
    m_retryCooldown = 0;
    m_failedAttempts = 0;
    m_allLoaded = false;
}

void FPAssets::resetRetry() {
    m_retryCooldown = 0;
    m_failedAttempts = 0;
    m_allLoaded = false;
}

void FPAssets::ensureLoaded(SDL_Renderer* renderer) {
    if (!renderer) return;
    if (m_renderer != renderer) {
        release();
        m_renderer = renderer;
    }
    if (m_allLoaded) return;
    if (m_retryCooldown > 0) {
        --m_retryCooldown;
        return;
    }

    // Never call SDL_CreateTextureFromSurface while a D3D9 device is lost/unreset (avoids INVALIDCALL spam).
    auto& f = sdl();
    if (f.renderGetD3D9Device) {
        IDirect3DDevice9* dev = f.renderGetD3D9Device(renderer);
        if (dev) {
            HRESULT coop = dev->TestCooperativeLevel();
            dev->Release();
            if (coop != D3D_OK) {
                m_retryCooldown = 30;
                return;
            }
        }
    }

    bool needOrig = !waterTex || !cliffTex || !roadTex || !balanceBarTex || !balanceArrowTex;
    if (!needOrig) {
        for (const auto& p : props) {
            if (!p.tex) { needOrig = true; break; }
        }
    }
    if (needOrig) loadOriginalGameTextures(renderer);
    if (!boulderTex) buildBoulderTexture(renderer);
    if (!softShadowTex) buildShadowTexture(renderer);

    bool ok = (waterTex && cliffTex && roadTex && boulderTex && softShadowTex);
    if (ok) {
        for (const auto& p : props) {
            if (!p.tex) { ok = false; break; }
        }
    }
    if (ok) {
        m_allLoaded = true;
        m_failedAttempts = 0;
        m_retryCooldown = 0;
    } else {
        ++m_failedAttempts;
        // Exponential backoff so a driver/device failure never spams 13 CRITICAL errors every frame.
        m_retryCooldown = (m_failedAttempts >= 3) ? 300 : 60;
    }
}

// Dynamically locates and loads SENSE: The Game's original embedded PNG textures from .rdata:
// - 1920x1080 turquoise watercolor flanks (png_02, ~1.35 MB)
// - 1920x1080 brown cliff & sand rim (png_03, ~0.63 MB)
// - 160x160 dirt road with grey pebble borders (png_14)
// - 8 flora, grass & stone sprites (png_05..12)
// - 300x50 balance bar & 171x105 golden arrow
void FPAssets::loadOriginalGameTextures(SDL_Renderer* renderer) {
    auto& f = sdl();
    if (!f.rwFromConstMem || !f.imgLoadTextureRW) return;

    const uint8_t* base = reinterpret_cast<const uint8_t*>(GetModuleHandleA(nullptr));
    if (!base) return;

    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;

    const uint8_t* rdata = nullptr;
    size_t rdataSize = 0;
    const auto* sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::strncmp(reinterpret_cast<const char*>(sec[i].Name), ".rdata", 6) == 0) {
            rdata = base + sec[i].VirtualAddress;
            rdataSize = sec[i].Misc.VirtualSize;
            break;
        }
    }
    if (!rdata || rdataSize < 64) return;

    static constexpr uint8_t kPngSig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    static constexpr struct { int w; int h; int slot; } kPropSpecs[kPropCount] = {
        {  9, 21, 0 }, // yellow flower
        {  9, 20, 1 }, // red flower
        { 23, 12, 2 }, // blue bellflower
        { 19, 23, 3 }, // pink bellflower
        { 25, 17, 4 }, // grass tuft
        { 14, 12, 5 }, // small pebble
        { 18, 16, 6 }, // double pebble
        { 15, 15, 7 }, // round stone
    };

    auto findPngLength = [](const uint8_t* ptr, size_t maxBytes) -> size_t {
        size_t pos = 8;
        while (pos + 12 <= maxBytes) {
            uint32_t chunkLen = readBE32(ptr + pos);
            if (pos + 12 + chunkLen > maxBytes) break;
            if (std::memcmp(ptr + pos + 4, "IEND", 4) == 0) {
                return pos + 12 + chunkLen;
            }
            pos += 12 + chunkLen;
        }
        return 0;
    };

    auto loadTex = [&](const uint8_t* ptr, size_t len) -> SDL_Texture* {
        void* rw = f.rwFromConstMem(ptr, static_cast<int>(len));
        if (!rw) return nullptr;
        SDL_Texture* tex = f.imgLoadTextureRW(renderer, rw, 1);
        if (tex && f.setTextureBlendMode) {
            f.setTextureBlendMode(tex, 1);
        }
        return tex;
    };

    for (size_t i = 0; i + 32 < rdataSize; ++i) {
        if (rdata[i] != 0x89 || std::memcmp(rdata + i, kPngSig, 8) != 0) continue;
        if (std::memcmp(rdata + i + 12, "IHDR", 4) != 0) continue;

        int w = static_cast<int>(readBE32(rdata + i + 16));
        int h = static_cast<int>(readBE32(rdata + i + 20));
        size_t pngLen = findPngLength(rdata + i, rdataSize - i);
        if (pngLen == 0) continue;

        if (w == 1920 && h == 1080) {
            // Distinguish turquoise watercolor layer (~1.35 MB) from brown cliff layer (~0.63 MB).
            if (pngLen > 900000 && !waterTex) {
                waterTex = loadTex(rdata + i, pngLen);
                waterW = w;
                waterH = h;
            } else if (pngLen <= 900000 && !cliffTex) {
                cliffTex = loadTex(rdata + i, pngLen);
                cliffW = w;
                cliffH = h;
            }
        } else if (w == 160 && h == 160 && !roadTex) {
            roadTex = loadTex(rdata + i, pngLen);
            roadW = w;
            roadH = h;
        } else if (w == 300 && h == 50 && !balanceBarTex) {
            balanceBarTex = loadTex(rdata + i, pngLen);
            balanceBarW = w;
            balanceBarH = h;
        } else if (w == 171 && h == 105 && !balanceArrowTex) {
            balanceArrowTex = loadTex(rdata + i, pngLen);
            balanceArrowW = w;
            balanceArrowH = h;
        } else {
            for (const auto& spec : kPropSpecs) {
                if (w == spec.w && h == spec.h && !props[spec.slot].tex) {
                    SDL_Texture* tex = loadTex(rdata + i, pngLen);
                    if (tex) {
                        props[spec.slot] = { tex, w, h };
                    }
                    break;
                }
            }
        }
    }
}

// Seamless 512x512 rock texture matched strictly to the original boulder sprite palette
// (#697067 .. #8C948A with subtle delicate pale curved fracture veins).
void FPAssets::buildBoulderTexture(SDL_Renderer* renderer) {
    auto& f = sdl();
    if (!f.createTexture || !f.updateTexture) return;

    constexpr int S = 512;
    boulderTex = f.createTexture(renderer, 0x16362004u, 0, S, S);
    if (!boulderTex) return;

    std::vector<uint32_t> px(S * S, 0);
    for (int y = 0; y < S; ++y) {
        float v = static_cast<float>(y) / static_cast<float>(S);
        for (int x = 0; x < S; ++x) {
            float u = static_cast<float>(x) / static_cast<float>(S);

            float n1 = tileableFbm(u, v, 5, 101);
            float n2 = tileableFbm(u, v, 10, 211);
            float fine = tileableNoise(u * 48.0f, v * 48.0f, 48, 48, 389);

            // Tactile weathered stone matching SENSE's original slate-olive boulder with crisp crevices & moss hints
            float cA = std::abs(tileableFbm(u + 0.14f, v + 0.28f, 4, 409) - 0.5f);
            float cB = std::abs(tileableFbm(u + 0.42f, v + 0.07f, 6, 503) - 0.5f);
            float vein = (1.0f - smoothstep(0.0012f, 0.011f, cA)) * 0.52f
                       + (1.0f - smoothstep(0.0012f, 0.008f, cB)) * 0.34f;
            float crack = (1.0f - smoothstep(0.000f, 0.006f, std::abs(tileableFbm(u + 0.61f, v + 0.33f, 5, 617) - 0.5f))) * 0.24f;

            float mottle = (n1 - 0.5f) * 0.30f + (n2 - 0.5f) * 0.18f + (fine - 0.5f) * 0.10f;
            float shade = std::clamp(0.98f + mottle - crack, 0.64f, 1.24f);

            float r = 116.0f * shade + vein * 28.0f;
            float g = 122.0f * shade + vein * 29.0f;
            float b = 114.0f * shade + vein * 26.0f;

            // Subtle warm pale lichen/mineral flecks catching sunlight
            float fleck = smoothstep(0.60f, 0.82f, n1 * 0.52f + n2 * 0.48f);
            r += fleck * 24.0f;
            g += fleck * 25.0f;
            b += fleck * 18.0f;

            px[y * S + x] = packARGB(
                255,
                static_cast<uint8_t>(std::clamp(r, 0.0f, 255.0f)),
                static_cast<uint8_t>(std::clamp(g, 0.0f, 255.0f)),
                static_cast<uint8_t>(std::clamp(b, 0.0f, 255.0f))
            );
        }
    }
    f.updateTexture(boulderTex, nullptr, px.data(), S * 4);
    if (f.setTextureBlendMode) {
        f.setTextureBlendMode(boulderTex, 1);
    }
}

void FPAssets::buildShadowTexture(SDL_Renderer* renderer) {
    auto& f = sdl();
    if (!f.createTexture || !f.updateTexture) return;

    constexpr int S = 64;
    softShadowTex = f.createTexture(renderer, 0x16362004u, 0, S, S);
    if (!softShadowTex) return;

    std::vector<uint32_t> px(S * S, 0);
    for (int y = 0; y < S; ++y) {
        float dy = (static_cast<float>(y) + 0.5f) / S * 2.0f - 1.0f;
        for (int x = 0; x < S; ++x) {
            float dx = (static_cast<float>(x) + 0.5f) / S * 2.0f - 1.0f;
            float d = std::sqrt(dx * dx + dy * dy);
            float a = std::clamp(1.0f - d, 0.0f, 1.0f);
            a = a * a;
            px[y * S + x] = packARGB(static_cast<uint8_t>(a * 255.0f), 0, 0, 0);
        }
    }
    f.updateTexture(softShadowTex, nullptr, px.data(), S * 4);
    if (f.setTextureBlendMode) {
        f.setTextureBlendMode(softShadowTex, 1);
    }
}

} // namespace sense::fp
