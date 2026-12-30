#pragma once

#include <api/types.hpp>
#include <array>

struct SDL_RendererInfo;
struct IDirect3DDevice9;
struct ID3D11Device;

namespace sense::fp {

struct SDLFuncs {
    using PFN_SDL_RenderGeometry = int(*)(SDL_Renderer*, SDL_Texture*, const SDL_Vertex*, int, const int*, int);
    using PFN_SDL_CreateTexture = SDL_Texture*(*)(SDL_Renderer*, uint32_t, int, int, int);
    using PFN_SDL_UpdateTexture = int(*)(SDL_Texture*, const SDL_Rect*, const void*, int);
    using PFN_SDL_DestroyTexture = void(*)(SDL_Texture*);
    using PFN_SDL_SetTextureColorMod = int(*)(SDL_Texture*, uint8_t, uint8_t, uint8_t);
    using PFN_SDL_SetTextureAlphaMod = int(*)(SDL_Texture*, uint8_t);
    using PFN_SDL_SetTextureBlendMode = int(*)(SDL_Texture*, int);
    using PFN_SDL_SetRenderDrawBlendMode = int(*)(SDL_Renderer*, int);
    using PFN_SDL_SetRenderDrawColor = int(*)(SDL_Renderer*, uint8_t, uint8_t, uint8_t, uint8_t);
    using PFN_SDL_RenderFillRect = int(*)(SDL_Renderer*, const SDL_Rect*);
    using PFN_SDL_RenderCopy = int(*)(SDL_Renderer*, SDL_Texture*, const SDL_Rect*, const SDL_Rect*);
    using PFN_SDL_RWFromConstMem = void*(*)(const void*, int);
    using PFN_SDL_SetRelativeMouseMode = int(*)(int);
    using PFN_SDL_GetKeyboardState = const uint8_t*(*)(int*);
    using PFN_SDL_GetWindowFlags = uint32_t(*)(SDL_Window*);
    using PFN_SDL_GetRendererInfo = int(*)(SDL_Renderer*, SDL_RendererInfo*);
    using PFN_SDL_RenderFlush = int(*)(SDL_Renderer*);
    using PFN_SDL_RenderGetD3D9Device = IDirect3DDevice9*(*)(SDL_Renderer*);
    using PFN_SDL_RenderGetD3D11Device = ID3D11Device*(*)(SDL_Renderer*);
    using PFN_IMG_LoadTexture_RW = SDL_Texture*(*)(SDL_Renderer*, void*, int);

    PFN_SDL_RenderGeometry renderGeometry = nullptr;
    PFN_SDL_CreateTexture createTexture = nullptr;
    PFN_SDL_UpdateTexture updateTexture = nullptr;
    PFN_SDL_DestroyTexture destroyTexture = nullptr;
    PFN_SDL_SetTextureColorMod setTextureColorMod = nullptr;
    PFN_SDL_SetTextureAlphaMod setTextureAlphaMod = nullptr;
    PFN_SDL_SetTextureBlendMode setTextureBlendMode = nullptr;
    PFN_SDL_SetRenderDrawBlendMode setRenderDrawBlendMode = nullptr;
    PFN_SDL_SetRenderDrawColor setRenderDrawColor = nullptr;
    PFN_SDL_RenderFillRect renderFillRect = nullptr;
    PFN_SDL_RenderCopy renderCopy = nullptr;
    PFN_SDL_RWFromConstMem rwFromConstMem = nullptr;
    PFN_SDL_SetRelativeMouseMode setRelativeMouseMode = nullptr;
    PFN_SDL_GetKeyboardState getKeyboardState = nullptr;
    PFN_SDL_GetWindowFlags getWindowFlags = nullptr;
    PFN_SDL_GetRendererInfo getRendererInfo = nullptr;
    PFN_SDL_RenderFlush renderFlush = nullptr;
    PFN_SDL_RenderGetD3D9Device renderGetD3D9Device = nullptr;
    PFN_SDL_RenderGetD3D11Device renderGetD3D11Device = nullptr;
    PFN_IMG_LoadTexture_RW imgLoadTextureRW = nullptr;

    bool initialized = false;
    void init();
};

SDLFuncs& sdl();

struct PropSprite {
    SDL_Texture* tex = nullptr;
    int w = 0;
    int h = 0;
};

class FPAssets {
public:
    FPAssets() = default;
    ~FPAssets();

    FPAssets(const FPAssets&) = delete;
    FPAssets& operator=(const FPAssets&) = delete;

    void ensureLoaded(SDL_Renderer* renderer);
    void resetRetry();
    void release();

    // Original game textures loaded directly from SENSE_THE_GAME.exe .rdata
    SDL_Texture* waterTex = nullptr;       // 1920x1080 turquoise watercolor flanks
    int waterW = 1920;
    int waterH = 1080;

    SDL_Texture* cliffTex = nullptr;       // 1920x1080 brown cliff & golden sand edges
    int cliffW = 1920;
    int cliffH = 1080;

    SDL_Texture* roadTex = nullptr;        // 160x160 dirt road with pebble edges
    int roadW = 160;
    int roadH = 160;

    SDL_Texture* balanceBarTex = nullptr;  // 300x50 original balance bar
    int balanceBarW = 300;
    int balanceBarH = 50;

    SDL_Texture* balanceArrowTex = nullptr; // 171x105 original golden arrow
    int balanceArrowW = 171;
    int balanceArrowH = 105;

    static constexpr int kPropCount = 8;
    std::array<PropSprite, kPropCount> props{}; // 8 original flowers, grass, and pebbles

    // High-resolution seamless rock texture matching SENSE's original boulder palette (for 3D boulder)
    SDL_Texture* boulderTex = nullptr;
    SDL_Texture* softShadowTex = nullptr;

private:
    void loadOriginalGameTextures(SDL_Renderer* renderer);
    void buildBoulderTexture(SDL_Renderer* renderer);
    void buildShadowTexture(SDL_Renderer* renderer);

    SDL_Renderer* m_renderer = nullptr;
    int m_retryCooldown = 0;
    int m_failedAttempts = 0;
    bool m_allLoaded = false;
};

} // namespace sense::fp
