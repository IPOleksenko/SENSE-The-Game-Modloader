#pragma once

#include "fp_assets.hpp"
#include "fp_shader.hpp"
#include "fp_world.hpp"
#include <string>
#include <vector>

namespace sense::fp {

enum class AnimalKind {
    Rabbit = 0,
    MeadowBird = 1,
    Fox = 2,
    Deer = 3,
    Butterfly = 4
};

struct AnimalRender {
    AnimalKind kind = AnimalKind::Rabbit;
    Vec3f pos{};
    float yaw = 0.0f;
    float animPhase = 0.0f;
    bool fleeing = false;
    float heightOffGround = 0.0f;
    int colorVar = 0;
};

struct FPState {
    // Camera / Player
    Vec3f camPos = { 0.0f, 1.78f, -4.1f };
    float yaw = 0.0f;
    float pitch = 0.0f;
    float fovDeg = 72.0f;
    float timeSec = 0.0f;

    // Mode flags
    bool classicBalance = false;
    bool showHud = true;
    bool endlessMode = false;
    bool mouseCaptured = false;
    bool hasLost = false;
    bool summitReached = false;

    // Ascent physics state
    float stamina = 100.0f;
    bool winded = false;
    bool boulderLocked = false;
    bool boulderFalling = false;
    bool boulderOnSlope = false;
    float boulderSplashAge = -1.0f;
    float heaveFlash = 0.0f;
    float slopeDeg = 4.0f;
    bool boulderRollingBack = false;
    bool boulderAtTerrace = true;
    bool nearBoulder = true;
    bool pushingBoulder = false;

    // Boulder 3D state
    Vec3f boulderPos = { 0.0f, 1.05f, 0.0f };
    float boulderRadius = kBoulderRadius;
    float boulderRollX = 0.0f;
    float boulderRollZ = 0.0f;
    float balance = 0.0f;
    int gameY = 0;

    // Fleeing rabbits & meadow birds
    const std::vector<AnimalRender>* animals = nullptr;

    // Checkpoint philosophical quote
    std::string activeLabel;
    std::string activeQuote;
    float quoteTimer = 0.0f;
    float quoteDuration = 6.5f;
};

enum class BoulderPass {
    Full = 0,
    Submerged = 1,
    AboveWater = 2
};

class FPRenderer {
public:
    FPRenderer() = default;

    void render(SDL_Renderer* renderer, FPAssets& assets, const FPState& state, int screenW, int screenH);
    void onDeviceReset() { m_shader.onDeviceReset(); }
    void release() { m_shader.release(); }

private:
    void renderSky(SDL_Renderer* renderer, const FPState& state, float horizonY, float focal,
                   const Vec3f& sunDir, int screenW, int screenH);
    void renderLowerSea(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                        float horizonY, float focal, int screenW, int screenH);
    void renderDistantIslands(SDL_Renderer* renderer, const FPState& state,
                              float horizonY, float focal, const Vec3f& sunDir, int screenW, int screenH);
    void renderSeaWildlife(SDL_Renderer* renderer, const FPState& state,
                           float horizonY, float focal, const Vec3f& sunDir, int screenW, int screenH);
    void renderPlateauAndCliffs(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                                float horizonY, float focal, const Vec3f& sunDir, int screenW, int screenH);
    void renderSpritesAndBoulder(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                                 float horizonY, float focal, const Vec3f& sunDir, int screenW, int screenH);
    void renderAnimals(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                       float horizonY, float focal, int screenW, int screenH, bool behindBoulder);
    void renderSeagulls(SDL_Renderer* renderer, const FPState& state,
                        float horizonY, float focal, int screenW, int screenH);
    void renderBoulder3D(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                         float horizonY, float focal, const Vec3f& sunDir, int screenW, int screenH,
                         BoulderPass pass = BoulderPass::Full);
    void renderHud(SDL_Renderer* renderer, FPAssets& assets, const FPState& state,
                   int screenW, int screenH);

    FPShader m_shader;
};

} // namespace sense::fp
