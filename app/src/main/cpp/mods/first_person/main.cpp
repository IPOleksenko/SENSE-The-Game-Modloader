#include <api/sense_api.hpp>
#include "fp_assets.hpp"
#include "fp_config.hpp"
#include "fp_renderer.hpp"
#include "fp_world.hpp"
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kSdlWindowEvent = 0x200;
constexpr uint32_t kSdlKeyDown = 0x300;
constexpr uint32_t kSdlKeyUp = 0x301;
constexpr uint32_t kSdlMouseMotion = 0x400;
constexpr uint32_t kSdlMouseButtonDown = 0x401;
constexpr uint32_t kSdlMouseButtonUp = 0x402;
constexpr uint32_t kSdlMouseWheel = 0x403;
constexpr uint32_t kSdlRenderTargetsReset = 0x2000;
constexpr uint32_t kSdlRenderDeviceReset = 0x2001;

constexpr uint8_t kWinHidden = 3;
constexpr uint8_t kWinResized = 5;
constexpr uint8_t kWinSizeChanged = 6;
constexpr uint8_t kWinMinimized = 7;
constexpr uint8_t kWinFocusGained = 12;
constexpr uint8_t kWinFocusLost = 13;

// Layout-independent USB HID scancodes (works identically on EN/RU/other keyboard layouts)
constexpr int kScA = 4;
constexpr int kScC = 6;
constexpr int kScD = 7;
constexpr int kScE = 8;
constexpr int kScQ = 20;
constexpr int kScR = 21;
constexpr int kScS = 22;
constexpr int kScW = 26;
constexpr int kScTab = 43;
constexpr int kScSpace = 44;
constexpr int kScF6 = 63;
constexpr int kScRight = 79;
constexpr int kScLeft = 80;
constexpr int kScDown = 81;
constexpr int kScUp = 82;
constexpr int kScLCtrl = 224;
constexpr int kScLShift = 225;
constexpr int kScLAlt = 226;
constexpr int kScRCtrl = 228;
constexpr int kScRShift = 229;
constexpr int kScRAlt = 230;

constexpr float kEyeHeightStand = 1.78f;
constexpr float kEyeHeightCrouch = 1.02f;
constexpr float kGravity = 22.0f;
constexpr float kJumpVel = 8.0f;
constexpr float kBoulderStartOffset = 4.2f;

struct AnimalSim {
    sense::fp::AnimalKind kind = sense::fp::AnimalKind::Rabbit;
    float x = 0.0f;
    float z = 0.0f;
    float yOff = 0.0f;
    float vx = 0.0f;
    float vy = 0.0f;
    float vz = 0.0f;
    float yaw = 0.0f;
    float animPhase = 0.0f;
    bool fleeing = false;
    float fleeTimer = 0.0f;
    int colorVar = 0;
};

} // namespace

class FirstPersonMod final : public sense::IMod {
public:
    [[nodiscard]] sense::ModInfo getInfo() const override {
        sense::ModInfo info;
        info.name = "First-Person Mode";
        info.version = "1.0.0";
        info.author = "SenseModTeam";
        info.description = "Standalone first-person mod with authentic original game finale, safe bidirectional F6 progress sync with Classic 2D, Disney golden-hour shaders, distant islands, smooth S-curve slope with physical boulder roll-off & water-splash loss, dolphins & fish, rabbits, foxes, deer, songbirds, butterflies, and seagulls.";
        return info;
    }

    ~FirstPersonMod() override {
        m_config.save();
        setRelativeMouse(false);
        m_renderer.release();
        m_assets.release();
    }

    void onInit() override {
        m_config.load();
        m_enabled = m_config.startEnabled;
        m_showHud = m_config.showHud;
        m_classicBalance = m_config.classicBalance;
        m_fovDeg = m_config.fovDeg;
        m_mouseSens = m_config.mouseSensitivity;
        m_moveSpeedSetting = m_config.moveSpeed;
        initAnimals(0.0f);
        sense::log("FirstPersonMod v15.0 initialized (authentic original finale, safe bidirectional F6 progress sync, Disney shaders, full wildlife).");
    }

    void onEvent(const SDL_Event& event, bool& consumed) override {
        if (event.type == kSdlRenderTargetsReset) {
            m_renderer.onDeviceReset();
            return;
        }
        if (event.type == kSdlRenderDeviceReset) {
            m_renderer.release();
            m_assets.release();
            return;
        }
        if (event.type == kSdlWindowEvent) {
            uint8_t we = event.window.event;
            if (we == kWinResized || we == kWinSizeChanged || we == kWinMinimized || we == kWinHidden) {
                m_renderer.onDeviceReset();
            }
            if (we == kWinFocusLost || we == kWinMinimized) {
                m_windowFocused = false;
                m_lmbDown = false;
                setRelativeMouse(false);
            } else if (we == kWinFocusGained) {
                m_windowFocused = true;
                m_assets.resetRetry();
            }
            return;
        }

        // While the original game's native finale is running (25000 -> finalAnimDone -> 25500 -> exit),
        // pass every input event straight through without consuming or capturing the cursor.
        if (m_inNativeFinale) return;

        // Toggle First-Person / Classic 2D view via F6 (physical scancode works on all keyboard layouts)
        if (event.type == kSdlKeyDown && event.key.repeat == 0 &&
            (event.key.keysym.sym == sense::Key_F6 || event.key.keysym.scancode == kScF6)) {
            toggleEnabled();
            consumed = true;
            return;
        }

        if (!m_enabled || !sense::player::isValid()) return;
        if (isExternalUiOpen()) return;

        // Preserve synthetic Endless Mode Space key injected by core API
        if ((event.type == kSdlKeyDown || event.type == kSdlKeyUp) &&
            event.key.keysym.scancode == kScSpace &&
            event.key.timestamp == 0) {
            return;
        }

        if (event.type == kSdlMouseMotion) {
            if (m_mouseCaptured) {
                if (m_skipMouseEvents > 0) {
                    --m_skipMouseEvents;
                    consumed = true;
                    return;
                }
                int rx = std::clamp(event.motion.xrel, -140, 140);
                int ry = std::clamp(event.motion.yrel, -140, 140);
                m_yaw += static_cast<float>(rx) * (m_mouseSens * sense::fp::kDegToRad);
                m_pitch -= static_cast<float>(ry) * (m_mouseSens * sense::fp::kDegToRad);
                m_pitch = std::clamp(m_pitch, -1.05f, 1.05f);
                m_yaw = sense::fp::wrapAngle(m_yaw);
            }
            consumed = true;
            return;
        }

        if (event.type == kSdlMouseButtonDown) {
            m_windowFocused = true;
            if (!m_mouseCaptured) {
                setRelativeMouse(true);
                consumed = true;
                return;
            }
            if (!m_boulderFalling) {
                if (event.button.button == 1) {
                    m_lmbDown = true;
                    if (m_classicBalance) {
                        performBalanceStep(sense::PlayerMove::Left);
                    } else if (m_nearBoulder) {
                        triggerPowerHeave();
                    }
                } else if (event.button.button == 3) {
                    if (m_classicBalance) {
                        performBalanceStep(sense::PlayerMove::Right);
                    } else {
                        if (m_boulderLocked) {
                            m_boulderLocked = false;
                        } else if (m_nearBoulder && !m_winded && m_stamina >= 10.0f) {
                            float dxB = m_boulderX - m_playerX;
                            float dzB = m_boulderZ - m_playerZ;
                            float distB = std::sqrt(dxB * dxB + dzB * dzB);
                            m_lockDist = std::clamp(distB, 2.55f, 4.40f);
                            m_boulderLocked = true;
                            m_boulderVelX = 0.0f;
                            m_boulderVelZ = 0.0f;
                        }
                    }
                }
            }
            consumed = true;
            return;
        }

        if (event.type == kSdlMouseButtonUp) {
            if (event.button.button == 1) m_lmbDown = false;
            consumed = true;
            return;
        }

        if (event.type == kSdlMouseWheel) {
            float dy = (event.wheel.preciseY != 0.0f) ? event.wheel.preciseY : static_cast<float>(event.wheel.y);
            if (dy != 0.0f) {
                m_fovDeg = std::clamp(m_fovDeg - dy * 2.5f, 50.0f, 110.0f);
                syncConfig();
                consumed = true;
            }
            return;
        }

        if (event.type == kSdlKeyDown || event.type == kSdlKeyUp) {
            const int32_t sym = event.key.keysym.sym;
            const int32_t sc = event.key.keysym.scancode;
            const bool freshPress = (event.type == kSdlKeyDown) && (event.key.repeat == 0);

            if (freshPress) {
                if (sc == kScR) {
                    if (sense::player::hasLost() || m_boulderFalling) {
                        sense::game::restart();
                        resetAllToStart();
                    }
                    consumed = true;
                    return;
                }
                if (sym == sense::Key_Tab || sc == kScTab) {
                    m_showHud = !m_showHud;
                    syncConfig();
                    consumed = true;
                    return;
                }
                if (m_classicBalance && !m_boulderFalling) {
                    if (sc == kScQ) { performBalanceStep(sense::PlayerMove::Left); consumed = true; return; }
                    if (sc == kScE) { performBalanceStep(sense::PlayerMove::Right); consumed = true; return; }
                }
            }

            switch (sc) {
                case kScW: case kScA: case kScS: case kScD:
                case kScQ: case kScE: case kScC: case kScSpace:
                case kScUp: case kScDown: case kScLeft: case kScRight:
                case kScTab: case kScR:
                    consumed = true;
                    return;
                default:
                    break;
            }
        }
    }

    void onUpdate(float deltaTime) override {
        auto& pc = sense::api().player();
        const bool playerReady = pc.isValid();

        if (!playerReady) {
            if (m_mouseCaptured) setRelativeMouse(false);
            m_worldInitialized = false;
            m_inNativeFinale = false;
            return;
        }

        const bool endless = sense::game::isEndlessMode();
        const int liveGameYInit = pc.getY();

        // Once the authentic original finale starts (25000 -> finalAnimDone -> 25500 -> exit),
        // leave player/speed/position completely to SENSE_THE_GAME.exe so the ending matches 1:1.
        if (m_inNativeFinale) {
            if (m_mouseCaptured) setRelativeMouse(false);
            if (endless || liveGameYInit < static_cast<int>(sense::CheckPoint::FINAL_START) - 500) {
                m_inNativeFinale = false;
                if (m_enabled) {
                    m_worldInitialized = true;
                    syncFromPlayer(true);
                }
            }
            return;
        }

        if (!m_enabled) {
            if (m_mouseCaptured) setRelativeMouse(false);
            return;
        }

        const float dt = std::clamp(deltaTime, 0.0f, 0.05f);
        m_elapsedTime += dt;
        if (m_quoteTimer > 0.0f) m_quoteTimer = std::max(0.0f, m_quoteTimer - dt);
        if (m_heaveFlash > 0.0f) m_heaveFlash = std::max(0.0f, m_heaveFlash - dt * 2.8f);
        if (m_heaveCooldown > 0.0f) m_heaveCooldown = std::max(0.0f, m_heaveCooldown - dt);

        if (!m_worldInitialized) {
            m_worldInitialized = true;
            syncFromPlayer(true);
            triggerQuoteForCheckpoint(pc.getY());
        }

        const bool extUi = isExternalUiOpen();
        const uint8_t* keys = sense::fp::sdl().getKeyboardState
            ? sense::fp::sdl().getKeyboardState(nullptr)
            : nullptr;
        const bool altHeld = keys && (keys[kScLAlt] || keys[kScRAlt]);

        if (auto* win = sense::lowlevel::getRawWindow(); win && sense::fp::sdl().getWindowFlags) {
            uint32_t wf = sense::fp::sdl().getWindowFlags(win);
            if (wf & 0x200u /* SDL_WINDOW_INPUT_FOCUS */) m_windowFocused = true;
            else if (wf & 0x040u /* SDL_WINDOW_MINIMIZED */) m_windowFocused = false;
        }

        const bool wantCapture = m_windowFocused && !extUi && !altHeld;
        if (wantCapture != m_mouseCaptured) {
            setRelativeMouse(wantCapture);
        }

        if (extUi) {
            m_lmbDown = false;
            return;
        }

        // Once the boulder physically splashes into the ocean, sink it with a splash and restart the game
        if (m_boulderFalling) {
            m_boulderSplashAge += dt;
            m_boulderFallVY -= 6.5f * dt; // water drag + buoyancy slows the sink
            m_boulderFallVY *= std::max(0.0f, 1.0f - 2.6f * dt);
            m_boulderVelX *= std::max(0.0f, 1.0f - 1.8f * dt);
            m_boulderVelZ *= std::max(0.0f, 1.0f - 1.8f * dt);
            m_boulderX += m_boulderVelX * dt;
            m_boulderZ += m_boulderVelZ * dt;
            m_boulderFallY += m_boulderFallVY * dt;
            m_boulderRollZ -= m_boulderVelX * dt / sense::fp::kBoulderRadius;
            m_boulderRollX += m_boulderVelZ * dt / sense::fp::kBoulderRadius;
            m_boulderFallTimer += dt;
            updateAnimals(dt);
            if (m_boulderFallTimer >= 1.65f) {
                sense::game::restart();
                resetAllToStart();
            }
            return;
        }

        // Follow external teleports (e.g., save state load or F12)
        const int liveGameY = pc.getY();
        if (m_hasWrittenGameY && std::abs(liveGameY - m_lastWrittenGameY) >= 8) {
            syncFromPlayer(false);
            if (m_inNativeFinale) return;
        }

        const bool hasLost = pc.hasLost();
        if (!endless && liveGameY >= static_cast<int>(sense::CheckPoint::FINAL_START)) {
            enterNativeFinale(pc);
            return;
        }

        float inputFwd = 0.0f;
        float inputRight = 0.0f;
        bool sprinting = false;
        bool crouching = false;
        float turnKey = 0.0f;

        if (!hasLost && keys) {
            if (keys[kScW] || keys[kScUp])    inputFwd += 1.0f;
            if (keys[kScS] || keys[kScDown])  inputFwd -= 1.0f;
            if (keys[kScD] || keys[kScRight]) inputRight += 1.0f;
            if (keys[kScA] || keys[kScLeft])  inputRight -= 1.0f;
            if (keys[kScLShift] || keys[kScRShift]) sprinting = true;
            if (keys[kScLCtrl] || keys[kScRCtrl] || keys[kScC]) crouching = true;

            if (keys[kScSpace] && m_grounded) {
                m_velY = kJumpVel;
                m_grounded = false;
            }

            if (!m_classicBalance) {
                if (keys[kScQ]) turnKey -= 1.0f;
                if (keys[kScE]) turnKey += 1.0f;
            }
        }

        if (std::abs(turnKey) > 0.01f) {
            m_yaw = sense::fp::wrapAngle(m_yaw + turnKey * 1.85f * dt);
        }

        const float sy = std::sin(m_yaw);
        const float cy = std::cos(m_yaw);
        sense::fp::Vec3f fwdMove = { sy, 0.0f, cy };
        sense::fp::Vec3f rightMove = { cy, 0.0f, -sy };
        sense::fp::Vec3f moveDir = fwdMove * inputFwd + rightMove * inputRight;
        if (float len = moveDir.length(); len > 1.0f) moveDir = moveDir / len;

        float speedMult = sprinting ? 1.95f : (crouching ? 0.55f : 1.0f);
        if (m_boulderLocked) speedMult *= (m_winded ? 0.62f : 0.84f);
        sense::fp::Vec3f targetVel = moveDir * (m_moveSpeedSetting * speedMult);
        float blend = std::min(1.0f, (m_grounded ? 12.0f : 4.5f) * dt);
        m_velXZ.x += (targetVel.x - m_velXZ.x) * blend;
        m_velXZ.z += (targetVel.z - m_velXZ.z) * blend;
        m_horizSpeed = std::sqrt(m_velXZ.x * m_velXZ.x + m_velXZ.z * m_velXZ.z);

        float limLeft = sense::fp::cliffTopX(m_playerZ, -1) + 0.55f;
        float limRight = sense::fp::cliffTopX(m_playerZ, +1) - 0.55f;
        m_playerX = std::clamp(m_playerX + m_velXZ.x * dt, limLeft, limRight);
        m_playerZ = std::max(-24.0f, m_playerZ + m_velXZ.z * dt);

        updateBoulderPhysics(dt, endless, hasLost, inputFwd);

        float targetEye = crouching ? kEyeHeightCrouch : kEyeHeightStand;
        m_eyeHeight += (targetEye - m_eyeHeight) * std::min(1.0f, 12.0f * dt);

        if (!m_grounded || m_velY > 0.0f) {
            m_velY -= kGravity * dt;
            m_jumpOffset += m_velY * dt;
            if (m_jumpOffset <= 0.0f) {
                m_jumpOffset = 0.0f;
                m_velY = 0.0f;
                m_grounded = true;
            }
        } else {
            m_jumpOffset = 0.0f;
        }
        m_playerY = sense::fp::plateauY(m_playerZ) + m_jumpOffset;

        updateAnimals(dt);

        if (hasLost) {
            m_boulderZ = std::max(0.0f, m_boulderZ - 12.0f * dt);
            m_boulderRollX -= 12.0f * dt / sense::fp::kBoulderRadius;
        }

        if (!hasLost && !m_boulderFalling) {
            if (!m_classicBalance) {
                pc.resetDefeat();
                float spd = pc.getSpeedNormal();
                if (m_pushingBoulder) {
                    spd = std::clamp(pc.getSpeedNormal() + m_boulderVelZ * 3.5f,
                                     pc.getSpeedMin() + 14.0f, pc.getSpeedMax() - 14.0f);
                } else if (m_boulderRollingBack) {
                    spd = std::max(pc.getSpeedMin() + 12.0f, pc.getSpeedNormal() - 20.0f);
                }
                pc.setSpeed(spd);
            }

            if (!endless && m_boulderZ >= sense::fp::kSummitZ - 0.1f) {
                enterNativeFinale(pc);
                return;
            }

            float syncZ = m_boulderZ;
            int desiredGameY = std::max(0, static_cast<int>(std::round(syncZ / sense::fp::kWorldScale)));
            if (!endless) {
                desiredGameY = std::min(desiredGameY, static_cast<int>(sense::CheckPoint::FINAL_START) - 1);
            }
            pc.setY(desiredGameY);
            m_lastWrittenGameY = desiredGameY;
            m_hasWrittenGameY = true;
            pc.setMoving(m_classicBalance && (m_pushingBoulder || m_boulderZ > 1.0f));
        }

        if (m_grounded && m_horizSpeed > 0.35f) {
            m_walkPhase += dt * (4.2f + m_horizSpeed * 0.42f);
        }

        checkCheckpointQuotes(pc.getY());
    }

    void onRender(SDL_Renderer* renderer) override {
        if (!renderer || !sense::player::isValid()) return;
        sense::Point winSize = sense::game::getWindowSize();
        if (winSize.x <= 0 || winSize.y <= 0) return;

        // Never paint over the original game's native finale sequence (25000 -> 25500).
        if (m_inNativeFinale) return;

        if (!m_enabled) {
            const bool endless = sense::game::isEndlessMode();
            if (!endless && sense::player::getY() >= static_cast<int>(sense::CheckPoint::FINAL_START)) {
                return;
            }
            // Subtle non-intrusive hint in Classic 2D mode so the user can always toggle back seamlessly
            auto& rc = sense::RenderController::instance();
            std::string hint = "F6  First-Person Mode";
            sense::Point sz = rc.getTextSize(hint, 0.92f);
            int bx = 16, by = winSize.y - sz.y - 22;
            if (auto fnBlend = sense::fp::sdl().setRenderDrawBlendMode) fnBlend(renderer, 1);
            if (auto fnCol = sense::fp::sdl().setRenderDrawColor) fnCol(renderer, 14, 24, 34, 138);
            if (auto fnFill = sense::fp::sdl().renderFillRect) {
                SDL_Rect r{ bx, by, sz.x + 22, sz.y + 10 };
                fnFill(renderer, &r);
            }
            rc.drawRect(renderer, sense::Rect(bx, by, sz.x + 22, sz.y + 10), sense::Color(245, 238, 220, 78));
            rc.drawText(renderer, hint, bx + 11, by + 5, sense::Color(255, 249, 236, 240), 0.92f, false);
            return;
        }

        auto& pc = sense::api().player();
        const bool endless = sense::game::isEndlessMode();
        float bobY = (m_grounded && m_horizSpeed > 0.35f)
            ? std::sin(m_walkPhase * 2.0f) * 0.045f * std::min(1.0f, m_horizSpeed / 10.0f)
            : 0.0f;

        m_animalRenders.clear();
        m_animalRenders.reserve(m_animals.size());
        for (const auto& a : m_animals) {
            float gy = sense::fp::plateauY(a.z);
            m_animalRenders.push_back({ a.kind, { a.x, gy + a.yOff, a.z }, a.yaw, a.animPhase, a.fleeing, a.yOff, a.colorVar });
        }

        sense::fp::FPState st;
        st.camPos = { m_playerX, m_playerY + m_eyeHeight + bobY, m_playerZ };
        st.yaw = m_yaw;
        st.pitch = m_pitch;
        st.fovDeg = std::clamp(m_fovDeg + m_heaveFlash * 4.0f - (m_boulderLocked ? 1.5f : 0.0f), 45.0f, 115.0f);
        st.timeSec = m_elapsedTime;

        st.classicBalance = m_classicBalance;
        st.showHud = m_showHud;
        st.endlessMode = endless;
        st.mouseCaptured = m_mouseCaptured;
        st.hasLost = pc.hasLost();
        st.summitReached = false;

        st.stamina = m_stamina;
        st.winded = m_winded;
        st.boulderLocked = m_boulderLocked;
        st.boulderFalling = m_boulderFalling;
        st.boulderOnSlope = m_boulderOnSlope;
        st.boulderSplashAge = m_boulderSplashAge;
        st.heaveFlash = m_heaveFlash;
        st.slopeDeg = std::atan(std::max(0.0f, sense::fp::plateauSlope(m_boulderZ))) * sense::fp::kRadToDeg;
        st.boulderRollingBack = m_boulderRollingBack;
        st.boulderAtTerrace = m_boulderAtTerrace;
        st.nearBoulder = m_nearBoulder;
        st.pushingBoulder = m_pushingBoulder;

        st.boulderPos = { m_boulderX, m_boulderFallY, m_boulderZ };
        st.boulderRadius = sense::fp::kBoulderRadius;
        st.boulderRollX = m_boulderRollX;
        st.boulderRollZ = m_boulderRollZ + (m_classicBalance ? pc.getBalance() * 0.25f : 0.0f);
        st.balance = pc.getBalance();
        st.gameY = pc.getY();

        st.animals = &m_animalRenders;
        st.activeLabel = m_activeLabel;
        st.activeQuote = m_activeQuote;
        st.quoteTimer = m_quoteTimer;
        st.quoteDuration = 6.5f;

        m_renderer.render(renderer, m_assets, st, winSize.x, winSize.y);
    }

private:
    bool isExternalUiOpen() const {
        return sense::ConsoleController::instance().isVisible()
            || sense::PhotoModeController::instance().isEnabled();
    }

    void toggleEnabled() {
        auto& pc = sense::api().player();
        const bool valid = pc.isValid();
        const bool endless = sense::game::isEndlessMode();

        m_lmbDown = false;
        m_boulderLocked = false;

        if (m_enabled) {
            // Switching First-Person -> Classic 2D: always sync Classic 2D strictly to the boulder position
            // (even if the player ran far ahead without the boulder).
            if (valid) {
                if (m_boulderFalling) {
                    sense::game::restart();
                    resetAllToStart();
                    m_savedClassicGameY = 0;
                    m_hasSavedClassicState = true;
                    m_enabled = false;
                    setRelativeMouse(false);
                    syncConfig();
                    return;
                }

                float progressZ = std::max(0.0f, m_boulderZ);
                if (!endless && progressZ >= sense::fp::kSummitZ - 0.1f) {
                    enterNativeFinale(pc);
                    syncConfig();
                    return;
                }

                int desiredGameY = static_cast<int>(std::round(progressZ / sense::fp::kWorldScale));
                if (!endless) {
                    desiredGameY = std::min(desiredGameY, static_cast<int>(sense::CheckPoint::FINAL_START) - 1);
                }

                m_savedClassicGameY = desiredGameY;
                m_hasSavedClassicState = true;
                m_boulderVelX = 0.0f;
                m_boulderVelZ = 0.0f;

                // Place Classic 2D safely at rest (speed=0, isMoving=false, lastMove=Undefined) so
                // switching modes never triggers instant auto-movement or accidental defeat!
                pc.resetDefeat();
                pc.setY(desiredGameY);
                pc.setSpeed(0.0f);
                pc.setMoving(false);
                pc.setLastMove(sense::PlayerMove::Undefined);
                m_lastWrittenGameY = desiredGameY;
                m_hasWrittenGameY = true;
            }
            m_enabled = false;
            setRelativeMouse(false);
        } else {
            // Switching Classic 2D -> First-Person: keep live 2D progress if moved, else restore exact FP pose & state
            m_enabled = true;
            if (valid) {
                const int liveY = std::max(0, pc.getY());
                if (!endless && liveY >= static_cast<int>(sense::CheckPoint::FINAL_START)) {
                    enterNativeFinale(pc);
                    syncConfig();
                    return;
                }
                const bool movedIn2D = !m_hasSavedClassicState || std::abs(liveY - m_savedClassicGameY) >= 1;
                if (movedIn2D || !m_worldInitialized) {
                    m_worldInitialized = true;
                    syncFromPlayer(true);
                } else {
                    m_lastWrittenGameY = liveY;
                    m_hasWrittenGameY = true;
                }
                pc.setMoving(false);
            }
            if (m_windowFocused && !isExternalUiOpen()) setRelativeMouse(true);
        }
        syncConfig();
    }

    void syncConfig() {
        m_config.startEnabled = true;
        m_config.showHud = m_showHud;
        m_config.classicBalance = m_classicBalance;
        m_config.fovDeg = m_fovDeg;
        m_config.mouseSensitivity = m_mouseSens;
        m_config.moveSpeed = m_moveSpeedSetting;
        m_config.clamp();
        m_config.save();
    }

    void setRelativeMouse(bool enable) {
        if (enable && !m_mouseCaptured) {
            m_skipMouseEvents = 2;
        }
        m_mouseCaptured = enable;
        if (auto fn = sense::fp::sdl().setRelativeMouseMode) {
            fn(enable ? 1 : 0);
        }
    }

    void performBalanceStep(sense::PlayerMove dir) {
        auto& pc = sense::api().player();
        if (!pc.isValid() || pc.hasLost()) return;
        pc.setMoving(true);
        pc.step(dir);
    }

    void triggerPowerHeave() {
        if (m_heaveCooldown > 0.0f || m_winded || m_stamina < 12.0f) return;
        float dxB = m_boulderX - m_playerX;
        float dzB = m_boulderZ - m_playerZ;
        float distB = std::sqrt(dxB * dxB + dzB * dzB);
        if (distB > 6.2f || distB < 0.001f) return;

        m_stamina = std::max(0.0f, m_stamina - 16.0f);
        if (m_stamina <= 0.5f) m_winded = true;
        if (m_boulderLocked) {
            m_lockDist = std::clamp(m_lockDist + 0.45f, 2.55f, 4.8f);
        } else {
            m_boulderVelZ += 7.5f;
            m_boulderVelX += (dxB / distB) * 3.8f;
        }
        m_heaveFlash = 1.0f;
        m_heaveCooldown = 0.42f;
        m_pushingBoulder = true;
    }

    void enterNativeFinale(sense::PlayerController& pc) {
        if (m_inNativeFinale) return;
        m_inNativeFinale = true;
        m_boulderLocked = false;
        m_lmbDown = false;
        m_boulderVelX = 0.0f;
        m_boulderVelZ = 0.0f;
        m_boulderZ = sense::fp::kSummitZ;
        setRelativeMouse(false);
        if (pc.isValid()) {
            pc.resetDefeat();
            pc.setY(static_cast<int>(sense::CheckPoint::FINAL_START));
            pc.setSpeed(pc.getSpeedNormal());
            pc.setMoving(true);
            pc.setLastMove(sense::PlayerMove::Undefined);
            m_lastWrittenGameY = static_cast<int>(sense::CheckPoint::FINAL_START);
            m_hasWrittenGameY = true;
        }
    }

    void triggerBoulderWaterLoss() {
        if (m_boulderFalling) return;
        m_boulderFalling = true;
        m_boulderLocked = false;
        m_lmbDown = false;
        m_boulderSplashAge = 0.0f;
        m_boulderFallTimer = 0.0f;
        m_boulderFallVY = std::min(m_boulderFallVY, -2.8f);
    }

    void updateBoulderPhysics(float dt, bool endless, bool hasLost, float inputFwd) {
        float dxB = m_boulderX - m_playerX;
        float dzB = m_boulderZ - m_playerZ;
        float distB = std::sqrt(dxB * dxB + dzB * dzB);
        m_nearBoulder = (distB < 6.2f);
        m_pushingBoulder = false;
        m_boulderRollingBack = false;

        float slope = sense::fp::slopeDZ(m_boulderZ, endless);
        m_boulderAtTerrace = (std::abs(slope) < 0.05f) || (!endless && m_boulderZ >= sense::fp::kSummitZ - 6.0f);

        for (const auto& cp : sense::fp::getCheckpoints()) {
            if (cp.gameY > 0 && m_boulderZ >= cp.worldZ + 1.0f && cp.worldZ > m_safeCheckpointZ) {
                m_safeCheckpointZ = cp.worldZ;
            }
        }

        if (hasLost) {
            m_boulderLocked = false;
            return;
        }

        const float minDist = sense::fp::kBoulderRadius + 1.40f;
        const float leftEdge = sense::fp::cliffTopX(m_boulderZ, -1);
        const float rightEdge = sense::fp::cliffTopX(m_boulderZ, +1);
        const float sideSlope = sense::fp::terrainSlopeX(m_boulderX, m_boulderZ);
        const bool onSlopeNow = (m_boulderX < leftEdge || m_boulderX > rightEdge);
        m_boulderOnSlope = onSlopeNow;

        // RMB toggle-lock: can hold right up to & slightly past the rounded lip (no instant loss!).
        // Only if dragged too far down the steep hillside does gravity tear it loose to tumble to the sea.
        if (m_boulderLocked) {
            float targetX = m_playerX + std::sin(m_yaw) * m_lockDist;
            float targetZ = std::max(m_safeCheckpointZ, m_playerZ + std::cos(m_yaw) * m_lockDist);
            if (!endless) targetZ = std::min(targetZ, sense::fp::kSummitZ);

            float prevBX = m_boulderX, prevBZ = m_boulderZ;
            float carryBlend = std::min(1.0f, 16.0f * dt);
            m_boulderX += (targetX - m_boulderX) * carryBlend;
            m_boulderZ += (targetZ - m_boulderZ) * carryBlend;
            m_boulderVelX = (dt > 1e-4f) ? ((m_boulderX - prevBX) / dt) : 0.0f;
            m_boulderVelZ = (dt > 1e-4f) ? ((m_boulderZ - prevBZ) / dt) : 0.0f;

            float groundY = sense::fp::terrainY(m_boulderX, m_boulderZ) + sense::fp::kBoulderRadius * 0.92f;
            m_boulderFallY = groundY;
            m_boulderFallVY = 0.0f;

            m_boulderRollX += (m_boulderZ - prevBZ) / sense::fp::kBoulderRadius;
            m_boulderRollZ -= (m_boulderX - prevBX) / sense::fp::kBoulderRadius;
            m_pushingBoulder = (m_horizSpeed > 0.35f);

            // Holding the boulder always drains stamina (extra drain when bracing it over the sloped shoulder)
            if (!m_classicBalance) {
                float holdDrain = 6.5f + std::abs(sideSlope) * 14.0f;
                if (m_pushingBoulder) {
                    holdDrain += 4.5f;
                    if (m_boulderVelZ > 0.25f && !m_boulderAtTerrace) {
                        holdDrain += 4.0f + std::max(0.0f, slope) * 5.0f;
                    }
                }
                m_stamina = std::max(0.0f, m_stamina - holdDrain * dt);
                if (m_stamina <= 0.5f) {
                    m_stamina = 0.0f;
                    m_winded = true;
                    m_boulderLocked = false;
                    return;
                }
            }

            m_lockDist += (std::min(m_lockDist, 3.8f) - m_lockDist) * std::min(1.0f, 1.5f * dt);

            float newLeft = sense::fp::cliffTopX(m_boulderZ, -1);
            float newRight = sense::fp::cliffTopX(m_boulderZ, +1);
            m_boulderOnSlope = (m_boulderX < newLeft || m_boulderX > newRight);
            // If dragged far down past the rounded lip onto the steep hillside, it slips free and rolls physically down!
            if (m_boulderX < newLeft - 3.2f || m_boulderX > newRight + 3.2f) {
                m_boulderLocked = false;
                m_boulderVelX += (m_boulderX < 0.0f ? -2.2f : 2.2f);
            }
            return;
        }

        bool inPushRange = (distB < sense::fp::kBoulderRadius + 2.5f && distB > 0.001f);
        float nx = inPushRange ? (dxB / distB) : 0.0f;
        float nz = inPushRange ? (dzB / distB) : 1.0f;
        float approachDot = m_velXZ.x * nx + m_velXZ.z * nz;
        bool wantPush = inPushRange && (approachDot > 0.25f || (m_lmbDown && inputFwd >= -0.05f));

        if (wantPush) {
            m_pushingBoulder = true;
            float power = m_winded ? 0.45f : 1.0f;
            float pushForce = (m_lmbDown ? 13.0f : 9.8f) * power * (m_classicBalance ? 0.72f : 1.0f);
            m_boulderVelX += nx * pushForce * 0.85f * dt;
            m_boulderVelZ += nz * pushForce * dt;

            if (!m_classicBalance) {
                float drain = (m_lmbDown ? 10.5f : 5.5f) * (0.75f + std::max(0.0f, slope) * 2.0f);
                if (m_boulderAtTerrace) drain *= 0.2f;
                m_stamina = std::max(0.0f, m_stamina - drain * dt);
                if (m_stamina <= 0.5f) m_winded = true;
            }
        } else {
            m_stamina = std::min(100.0f, m_stamina + (m_boulderAtTerrace ? 30.0f : 22.0f) * dt);
            if (m_winded && m_stamina > 24.0f) m_winded = false;
        }

        // Real lateral gravity accelerates the boulder down the smooth S-curve slope ONLY once it rolls past the lip!
        if (onSlopeNow) {
            m_boulderVelX += -sideSlope * 22.0f * dt;
            m_boulderVelZ += -sense::fp::plateauSlope(m_boulderZ) * 2.2f * dt;
            m_boulderVelX *= std::max(0.0f, 1.0f - 0.35f * dt);
            m_boulderVelZ *= std::max(0.0f, 1.0f - 0.55f * dt);
            m_boulderVelX = std::clamp(m_boulderVelX, -18.0f, 18.0f);
            m_boulderVelZ = std::clamp(m_boulderVelZ, -11.0f, 13.5f);
        } else {
            m_boulderVelZ += (m_boulderAtTerrace ? 0.0f : -slope * 8.5f) * dt;
            float drag = m_boulderAtTerrace ? 3.6f : 1.4f;
            m_boulderVelZ *= std::max(0.0f, 1.0f - drag * dt);
            m_boulderVelX *= std::max(0.0f, 1.0f - 2.6f * dt);
            m_boulderVelZ = std::clamp(m_boulderVelZ, -9.0f, 12.5f);
            m_boulderVelX = std::clamp(m_boulderVelX, -8.5f, 8.5f);
        }

        float prevBX = m_boulderX, prevBZ = m_boulderZ;
        m_boulderX += m_boulderVelX * dt;
        m_boulderZ += m_boulderVelZ * dt;

        // Real vertical terrain contact & slight bounce while rolling down the curved coastal slope
        float groundY = sense::fp::terrainY(m_boulderX, m_boulderZ) + sense::fp::kBoulderRadius * 0.92f;
        m_boulderFallVY -= 21.0f * dt;
        m_boulderFallY += m_boulderFallVY * dt;
        if (m_boulderFallY <= groundY) {
            if (onSlopeNow && m_boulderFallVY < -2.6f) {
                m_boulderFallVY = -m_boulderFallVY * 0.28f;
            } else {
                m_boulderFallVY = 0.0f;
            }
            m_boulderFallY = groundY;
        }

        int side = (m_boulderX < 0.0f) ? -1 : 1;
        float topW = std::abs(sense::fp::cliffTopX(m_boulderZ, side));
        float botW = std::abs(sense::fp::cliffBotX(m_boulderZ, side));
        m_boulderOnSlope = (std::abs(m_boulderX) > topW);

        // Loss triggers ONLY when the boulder physically rolls all the way past the beach into open ocean!
        if (std::abs(m_boulderX) >= botW + sense::fp::kSandWidthM * 1.15f &&
            m_boulderFallY <= -sense::fp::kSeaDropM + sense::fp::kBoulderRadius * 0.96f) {
            triggerBoulderWaterLoss();
            return;
        }

        if (m_boulderZ < m_safeCheckpointZ) { m_boulderZ = m_safeCheckpointZ; m_boulderVelZ = 0.0f; }
        if (!endless && m_boulderZ > sense::fp::kSummitZ) {
            m_boulderZ = sense::fp::kSummitZ;
            m_boulderVelZ = 0.0f;
        }

        m_boulderRollX += (m_boulderZ - prevBZ) / sense::fp::kBoulderRadius;
        m_boulderRollZ -= (m_boulderX - prevBX) / sense::fp::kBoulderRadius;
        m_boulderRollingBack = (m_boulderVelZ < -0.55f && (m_boulderZ - prevBZ) < -0.002f);

        // Keep player outside solid boulder
        float newDx = m_boulderX - m_playerX;
        float newDz = m_boulderZ - m_playerZ;
        float newDist = std::sqrt(newDx * newDx + newDz * newDz);
        if (newDist < minDist && newDist > 0.001f) {
            float corr = minDist - newDist;
            m_playerX -= (newDx / newDist) * corr;
            m_playerZ -= (newDz / newDist) * corr;
        }
    }

    void initAnimals(float baseZ) {
        m_animals.clear();
        m_animals.reserve(60);

        // 14 hopping meadow rabbits (including 3 right ahead of spawn)
        for (int i = 0; i < 14; ++i) {
            AnimalSim a;
            a.kind = sense::fp::AnimalKind::Rabbit;
            float side = (i % 2 == 0) ? -1.0f : 1.0f;
            a.x = side * (2.8f + sense::fp::hash2D(i, 7, 3001) * 5.0f);
            a.z = baseZ + (i < 4 ? (4.0f + i * 3.4f) : (16.0f + (i - 3) * 5.2f));
            a.yaw = sense::fp::hash2D(i, 17, 3011) * sense::fp::kTwoPi - sense::fp::kPi;
            a.animPhase = sense::fp::hash2D(i, 29, 3023) * sense::fp::kTwoPi;
            a.colorVar = i % 3;
            m_animals.push_back(a);
        }

        // 12 cheerful meadow songbirds pecking near road & flowers
        for (int i = 0; i < 12; ++i) {
            AnimalSim a;
            a.kind = sense::fp::AnimalKind::MeadowBird;
            float side = (i % 2 == 0) ? 1.0f : -1.0f;
            a.x = side * (1.2f + sense::fp::hash2D(i, 41, 4001) * 5.6f);
            a.z = baseZ + (i < 4 ? (5.2f + i * 3.2f) : (17.0f + (i - 3) * 5.4f));
            a.yaw = sense::fp::hash2D(i, 53, 4013) * sense::fp::kTwoPi - sense::fp::kPi;
            a.animPhase = sense::fp::hash2D(i, 67, 4027) * sense::fp::kTwoPi;
            a.colorVar = i % 3;
            m_animals.push_back(a);
        }

        // 5 playful red & cream foxes trotting along the sunlit meadow & hillsides
        for (int i = 0; i < 5; ++i) {
            AnimalSim a;
            a.kind = sense::fp::AnimalKind::Fox;
            float side = (i % 2 == 0) ? -1.0f : 1.0f;
            a.x = side * (3.6f + sense::fp::hash2D(i, 83, 4201) * 4.4f);
            a.z = baseZ + (i == 0 ? 11.5f : (22.0f + i * 14.5f));
            a.yaw = sense::fp::hash2D(i, 97, 4211) * sense::fp::kTwoPi - sense::fp::kPi;
            a.animPhase = sense::fp::hash2D(i, 101, 4219) * sense::fp::kTwoPi;
            a.colorVar = i % 2;
            m_animals.push_back(a);
        }

        // 5 graceful coastal deer / fawns grazing near the sweeping meadow rim
        for (int i = 0; i < 5; ++i) {
            AnimalSim a;
            a.kind = sense::fp::AnimalKind::Deer;
            float side = (i % 2 == 0) ? 1.0f : -1.0f;
            a.x = side * (4.8f + sense::fp::hash2D(i, 113, 4409) * 3.8f);
            a.z = baseZ + (i == 0 ? 16.5f : (28.0f + i * 15.5f));
            a.yaw = sense::fp::hash2D(i, 127, 4421) * sense::fp::kTwoPi - sense::fp::kPi;
            a.animPhase = sense::fp::hash2D(i, 131, 4441) * sense::fp::kTwoPi;
            a.colorVar = i % 2;
            m_animals.push_back(a);
        }

        // 24 fluttering colorful butterflies dancing above the wildflowers
        for (int i = 0; i < 24; ++i) {
            AnimalSim a;
            a.kind = sense::fp::AnimalKind::Butterfly;
            float side = (i % 2 == 0) ? -1.0f : 1.0f;
            a.x = side * (1.8f + sense::fp::hash2D(i, 149, 4603) * 6.8f);
            a.z = baseZ + 2.0f + sense::fp::hash2D(i, 157, 4621) * 58.0f;
            a.yOff = 0.85f + sense::fp::hash2D(i, 163, 4637) * 1.45f;
            a.yaw = sense::fp::hash2D(i, 173, 4649) * sense::fp::kTwoPi - sense::fp::kPi;
            a.animPhase = sense::fp::hash2D(i, 179, 4657) * sense::fp::kTwoPi;
            a.colorVar = i % 4;
            m_animals.push_back(a);
        }
    }

    void updateAnimals(float dt) {
        for (size_t i = 0; i < m_animals.size(); ++i) {
            auto& a = m_animals[i];
            float dxB = a.x - m_boulderX;
            float dzB = a.z - m_boulderZ;
            float dB = std::sqrt(dxB * dxB + dzB * dzB);
            float bLen = std::max(0.001f, dB);
            float dirX = dxB / bLen;
            float dirZ = dzB / bLen;

            // Respawn far-away animals ahead along the climb so the mountain always feels vibrantly alive
            float maxBack = (a.kind == sense::fp::AnimalKind::Butterfly) ? 28.0f : 42.0f;
            float maxFwd = (a.kind == sense::fp::AnimalKind::Deer || a.kind == sense::fp::AnimalKind::Fox) ? 96.0f : 78.0f;
            float refZ = m_playerZ;
            if (a.z < refZ - maxBack || a.z > refZ + maxFwd || a.yOff > 28.0f || std::abs(a.x) > 42.0f) {
                float side = ((static_cast<int>(i) + static_cast<int>(m_elapsedTime * 3.0f)) % 2 == 0) ? -1.0f : 1.0f;
                a.x = side * (2.2f + sense::fp::hash2D(static_cast<int>(i), static_cast<int>(m_elapsedTime * 7.0f), 8011) * 5.8f);
                a.z = refZ + 18.0f + sense::fp::hash2D(static_cast<int>(i), static_cast<int>(refZ), 8039) * (maxFwd - 24.0f);
                a.yOff = (a.kind == sense::fp::AnimalKind::Butterfly) ? (0.9f + sense::fp::hash2D(static_cast<int>(i), 5, 8053) * 1.4f) : 0.0f;
                a.vx = a.vy = a.vz = 0.0f;
                a.fleeing = false;
                a.fleeTimer = 0.0f;
                continue;
            }

            // Butterflies flutter playfully in airy figure-8s over flowers, scattering radially away from the boulder
            if (a.kind == sense::fp::AnimalKind::Butterfly) {
                a.animPhase += dt * (a.fleeing ? 26.0f : 17.5f);
                float driftYaw = std::sin(m_elapsedTime * 1.3f + static_cast<float>(i) * 1.7f) * 2.1f;
                float spd = a.fleeing ? 5.6f : 1.35f;
                if (dB < 6.0f) {
                    a.fleeing = true;
                    a.fleeTimer = 2.0f;
                    a.vx = dirX * spd;
                    a.vz = dirZ * spd;
                } else if (a.fleeing) {
                    a.fleeTimer -= dt;
                    if (a.fleeTimer <= 0.0f) a.fleeing = false;
                } else {
                    a.vx = std::sin(driftYaw) * spd;
                    a.vz = std::cos(driftYaw) * spd * 0.6f;
                }
                a.x += a.vx * dt;
                a.z += a.vz * dt;
                float leftLim = sense::fp::cliffTopX(a.z, -1) + 0.6f;
                float rightLim = sense::fp::cliffTopX(a.z, +1) - 0.6f;
                a.x = std::clamp(a.x, leftLim, rightLim);
                a.yOff = 1.05f + 0.45f * std::sin(m_elapsedTime * 2.1f + static_cast<float>(i) * 2.4f);
                if (a.fleeing) a.yOff += 0.35f;
                a.yaw = std::atan2(a.vx, a.vz);
                continue;
            }

            float triggerRange = 10.5f;
            float baseFleeSpd = 8.4f + static_cast<float>(i % 3) * 1.1f;
            if (a.kind == sense::fp::AnimalKind::MeadowBird) {
                triggerRange = 11.5f;
                baseFleeSpd = 9.5f + static_cast<float>(i % 3) * 1.5f;
            } else if (a.kind == sense::fp::AnimalKind::Fox) {
                triggerRange = 13.0f;
                baseFleeSpd = 10.2f + static_cast<float>(i % 2) * 1.4f;
            } else if (a.kind == sense::fp::AnimalKind::Deer) {
                triggerRange = 15.5f;
                baseFleeSpd = 11.4f + static_cast<float>(i % 2) * 1.6f;
            }

            if (!a.fleeing && dB < triggerRange) {
                a.fleeing = true;
                a.fleeTimer = (a.kind == sense::fp::AnimalKind::MeadowBird) ? 5.5f : 3.8f;
                // True radial flee vector directly away from the boulder (can run left, right, forward, or backward!)
                a.vx = dirX * baseFleeSpd;
                a.vz = dirZ * baseFleeSpd;
                if (a.kind == sense::fp::AnimalKind::MeadowBird) {
                    a.vy = 4.6f + static_cast<float>(i % 2) * 1.4f;
                }
                a.yaw = std::atan2(a.vx, a.vz);
            }

            if (a.fleeing) {
                a.fleeTimer -= dt;
                // Keep dynamically steering away from the boulder while it stays close
                if (dB < triggerRange + 5.0f) {
                    float steer = std::min(1.0f, 7.0f * dt);
                    a.vx += (dirX * baseFleeSpd - a.vx) * steer;
                    a.vz += (dirZ * baseFleeSpd - a.vz) * steer;
                    a.fleeTimer = std::max(a.fleeTimer, 1.4f);
                }
                a.x += a.vx * dt;
                a.z += a.vz * dt;
                if (a.kind == sense::fp::AnimalKind::MeadowBird) {
                    a.animPhase += dt * 22.0f;
                    a.yOff += a.vy * dt;
                    a.vy = std::min(7.5f, a.vy + 0.8f * dt);
                    a.yaw = std::atan2(a.vx, a.vz);
                } else {
                    float animRate = (a.kind == sense::fp::AnimalKind::Rabbit) ? 15.0f
                                   : (a.kind == sense::fp::AnimalKind::Fox) ? 13.5f : 10.5f;
                    float hopH = (a.kind == sense::fp::AnimalKind::Rabbit) ? 0.52f
                               : (a.kind == sense::fp::AnimalKind::Fox) ? 0.34f : 0.86f;
                    a.animPhase += dt * animRate;
                    a.yOff = std::abs(std::sin(a.animPhase * 0.5f)) * hopH;
                    float leftLim = sense::fp::cliffTopX(a.z, -1) + 0.90f;
                    float rightLim = sense::fp::cliffTopX(a.z, +1) - 0.90f;
                    // Slide sideways/away along the cliff rim relative to the boulder (never forced strictly forward!)
                    float zAwaySign = (dzB >= 0.0f) ? 1.0f : -1.0f;
                    if (a.x < leftLim) {
                        a.x = leftLim;
                        a.vx = std::abs(a.vx) * 0.25f;
                        a.vz = zAwaySign * std::max(baseFleeSpd * 0.72f, std::abs(a.vz));
                    }
                    if (a.x > rightLim) {
                        a.x = rightLim;
                        a.vx = -std::abs(a.vx) * 0.25f;
                        a.vz = zAwaySign * std::max(baseFleeSpd * 0.72f, std::abs(a.vz));
                    }
                    a.yaw = std::atan2(a.vx, a.vz);
                    if (a.fleeTimer <= 0.0f && dB > (triggerRange + 5.5f)) {
                        a.fleeing = false;
                        a.yOff = 0.0f;
                        a.vx = a.vz = 0.0f;
                    }
                }
            } else {
                // Lively calm idle grazing / trotting / pecking animation
                if (a.kind == sense::fp::AnimalKind::Fox) {
                    a.animPhase += dt * 4.4f;
                    float wander = std::sin(m_elapsedTime * 0.7f + static_cast<float>(i) * 2.1f);
                    a.x += wander * 1.15f * dt;
                    float leftLim = sense::fp::cliffTopX(a.z, -1) + 1.0f;
                    float rightLim = sense::fp::cliffTopX(a.z, +1) - 1.0f;
                    a.x = std::clamp(a.x, leftLim, rightLim);
                    if (std::abs(wander) > 0.15f) a.yaw = std::atan2(wander, 0.35f);
                    a.yOff = std::abs(std::sin(a.animPhase)) * 0.05f;
                } else if (a.kind == sense::fp::AnimalKind::Deer) {
                    a.animPhase += dt * 2.2f;
                    a.yOff = std::max(0.0f, std::sin(a.animPhase) * 0.03f);
                } else {
                    a.animPhase += dt * (a.kind == sense::fp::AnimalKind::Rabbit ? 2.4f : 4.2f);
                    a.yOff = (a.kind == sense::fp::AnimalKind::Rabbit)
                        ? std::max(0.0f, std::sin(a.animPhase * 0.8f) * 0.04f)
                        : std::max(0.0f, std::sin(a.animPhase * 1.4f) * 0.06f);
                }
            }
        }
    }

    void syncFromPlayer(bool resetAngles) {
        auto& pc = sense::api().player();
        const bool endless = sense::game::isEndlessMode();
        float z = std::max(0.0f, static_cast<float>(pc.getY()) * sense::fp::kWorldScale);

        if (!endless && pc.getY() >= static_cast<int>(sense::CheckPoint::FINAL_START)) {
            enterNativeFinale(pc);
            return;
        }

        m_boulderX = 0.0f;
        m_boulderZ = z;
        m_boulderVelX = 0.0f;
        m_boulderVelZ = 0.0f;
        m_boulderFalling = false;
        m_boulderOnSlope = false;
        m_boulderSplashAge = -1.0f;
        m_boulderFallY = sense::fp::plateauY(z) + sense::fp::kBoulderRadius * 0.92f;
        m_boulderFallVY = 0.0f;
        m_boulderFallTimer = 0.0f;
        m_boulderLocked = false;
        m_playerX = 0.0f;
        m_playerZ = z - kBoulderStartOffset;
        m_jumpOffset = 0.0f;
        m_playerY = sense::fp::plateauY(m_playerZ);
        m_velXZ = {};
        m_velY = 0.0f;
        m_grounded = true;

        m_safeCheckpointZ = 0.0f;
        for (const auto& cp : sense::fp::getCheckpoints()) {
            if (cp.gameY > 0 && z >= cp.worldZ - 1.0f) m_safeCheckpointZ = cp.worldZ;
        }

        if (resetAngles || (!endless && z >= sense::fp::kSummitZ - 1.0f)) {
            m_yaw = 0.0f;
            m_pitch = 0.02f;
        }

        initAnimals(z);
        m_lastWrittenGameY = pc.getY();
        m_hasWrittenGameY = true;
        m_lastQuoteIdx = findLatestCheckpointIndex(pc.getY());
        if (pc.getY() >= 500) triggerQuoteForCheckpoint(pc.getY());
    }

    void resetAllToStart() {
        m_boulderX = 0.0f;
        m_boulderZ = 0.0f;
        m_boulderVelX = 0.0f;
        m_boulderVelZ = 0.0f;
        m_boulderRollX = 0.0f;
        m_boulderRollZ = 0.0f;
        m_boulderLocked = false;
        m_boulderFalling = false;
        m_boulderOnSlope = false;
        m_boulderSplashAge = -1.0f;
        m_boulderFallY = sense::fp::kBoulderRadius * 0.92f;
        m_boulderFallVY = 0.0f;
        m_boulderFallTimer = 0.0f;
        m_safeCheckpointZ = 0.0f;
        m_stamina = 100.0f;
        m_winded = false;
        m_playerX = 0.0f;
        m_playerZ = -kBoulderStartOffset;
        m_jumpOffset = 0.0f;
        m_playerY = 0.0f;
        m_velXZ = {};
        m_velY = 0.0f;
        m_grounded = true;
        m_yaw = 0.0f;
        m_pitch = 0.02f;
        m_inNativeFinale = false;
        m_lastWrittenGameY = 0;
        m_lastQuoteIdx = -1;
        initAnimals(0.0f);
        triggerQuoteForCheckpoint(0);
    }

    int findLatestCheckpointIndex(int gameY) const {
        const auto& cps = sense::fp::getCheckpoints();
        int best = -1;
        for (size_t i = 0; i < cps.size(); ++i) {
            if (gameY >= cps[i].gameY) best = static_cast<int>(i);
        }
        return best;
    }

    void triggerQuoteForCheckpoint(int gameY) {
        int idx = findLatestCheckpointIndex(gameY);
        if (idx >= 0) {
            const auto& cp = sense::fp::getCheckpoints()[idx];
            m_activeLabel = cp.label;
            m_activeQuote = cp.quote;
            m_quoteTimer = 6.5f;
            m_lastQuoteIdx = idx;
        }
    }

    void checkCheckpointQuotes(int gameY) {
        int idx = findLatestCheckpointIndex(gameY);
        if (idx > m_lastQuoteIdx) {
            const auto& cp = sense::fp::getCheckpoints()[idx];
            m_activeLabel = cp.label;
            m_activeQuote = cp.quote;
            m_quoteTimer = 6.5f;
            m_lastQuoteIdx = idx;
        } else if (idx < m_lastQuoteIdx) {
            m_lastQuoteIdx = idx;
        }
    }

    sense::fp::ModConfig m_config;
    bool m_enabled = true;
    bool m_classicBalance = false;
    bool m_showHud = true;
    float m_fovDeg = 72.0f;
    float m_mouseSens = 0.18f;
    float m_moveSpeedSetting = 11.0f;

    bool m_windowFocused = true;
    bool m_mouseCaptured = false;
    int m_skipMouseEvents = 0;
    bool m_lmbDown = false;
    float m_elapsedTime = 0.0f;

    bool m_worldInitialized = false;
    float m_playerX = 0.0f;
    float m_playerY = 0.0f;
    float m_jumpOffset = 0.0f;
    float m_playerZ = -kBoulderStartOffset;
    float m_eyeHeight = kEyeHeightStand;
    float m_yaw = 0.0f;
    float m_pitch = 0.02f;
    sense::fp::Vec3f m_velXZ{};
    float m_velY = 0.0f;
    float m_horizSpeed = 0.0f;
    bool m_grounded = true;
    float m_walkPhase = 0.0f;

    float m_boulderX = 0.0f;
    float m_boulderZ = 0.0f;
    float m_boulderVelX = 0.0f;
    float m_boulderVelZ = 0.0f;
    float m_boulderRollX = 0.0f;
    float m_boulderRollZ = 0.0f;
    bool m_nearBoulder = true;
    bool m_pushingBoulder = false;
    bool m_boulderLocked = false;
    float m_lockDist = 3.5f;
    bool m_boulderFalling = false;
    bool m_boulderOnSlope = false;
    float m_boulderSplashAge = -1.0f;
    float m_boulderFallY = sense::fp::kBoulderRadius * 0.92f;
    float m_boulderFallVY = 0.0f;
    float m_boulderFallTimer = 0.0f;
    bool m_boulderRollingBack = false;
    bool m_boulderAtTerrace = true;
    float m_safeCheckpointZ = 0.0f;

    float m_stamina = 100.0f;
    bool m_winded = false;
    float m_heaveFlash = 0.0f;
    float m_heaveCooldown = 0.0f;

    bool m_inNativeFinale = false;
    int m_lastWrittenGameY = 0;
    bool m_hasWrittenGameY = false;
    int m_savedClassicGameY = 0;
    bool m_hasSavedClassicState = false;
    int m_lastQuoteIdx = -1;
    std::string m_activeLabel;
    std::string m_activeQuote;
    float m_quoteTimer = 0.0f;

    std::vector<AnimalSim> m_animals;
    std::vector<sense::fp::AnimalRender> m_animalRenders;

    sense::fp::FPAssets m_assets;
    sense::fp::FPRenderer m_renderer;
};

REGISTER_MOD(FirstPersonMod)
