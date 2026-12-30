#pragma once

#include <algorithm>
#include <fstream>
#include <sstream>
#include <string>

namespace sense::fp {

struct ModConfig {
    bool startEnabled = true;
    bool showHud = true;
    bool classicBalance = false;
    float fovDeg = 72.0f;
    float mouseSensitivity = 0.18f;
    float moveSpeed = 11.0f;

    static constexpr const char* kDefaultPath = "mods/first_person.ini";

    void clamp() {
        fovDeg = std::clamp(fovDeg, 50.0f, 110.0f);
        mouseSensitivity = std::clamp(mouseSensitivity, 0.05f, 0.60f);
        moveSpeed = std::clamp(moveSpeed, 4.0f, 35.0f);
    }

    void load(const char* path = kDefaultPath) {
        std::ifstream in(path);
        if (!in.is_open()) return;

        std::string line;
        while (std::getline(in, line)) {
            if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
            auto eq = line.find('=');
            if (eq == std::string::npos) continue;

            std::string key = line.substr(0, eq);
            std::string val = line.substr(eq + 1);
            try {
                if (key == "start_enabled")         startEnabled = (val == "1" || val == "true");
                else if (key == "show_hud")         showHud = (val == "1" || val == "true");
                else if (key == "classic_balance")  classicBalance = (val == "1" || val == "true");
                else if (key == "fov")              fovDeg = std::stof(val);
                else if (key == "mouse_sensitivity") mouseSensitivity = std::stof(val);
                else if (key == "move_speed")       moveSpeed = std::stof(val);
            } catch (...) {
                // Ignore malformed config entries cleanly.
            }
        }
        clamp();
    }

    void save(const char* path = kDefaultPath) const {
        std::ofstream out(path, std::ios::trunc);
        if (!out.is_open()) return;
        out << "[first_person]\n";
        out << "start_enabled=" << (startEnabled ? 1 : 0) << "\n";
        out << "show_hud=" << (showHud ? 1 : 0) << "\n";
        out << "classic_balance=" << (classicBalance ? 1 : 0) << "\n";
        out << "fov=" << fovDeg << "\n";
        out << "mouse_sensitivity=" << mouseSensitivity << "\n";
        out << "move_speed=" << moveSpeed << "\n";
    }
};

} // namespace sense::fp
