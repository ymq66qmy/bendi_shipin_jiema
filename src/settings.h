#pragma once
#include "decoder.h"
#include <algorithm>
#include <array>
#include <cmath>

struct PlaybackFps {
    static constexpr double fallback = 25;
    static constexpr double minimum = 1, maximum = 240;
    static constexpr std::array<double, 12> presets{
        10, 15, 20, 24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 50, 60000.0 / 1001, 60, 120
    };
    double fixed = fallback;
    bool followSource = false;

    double effective(double source) const {
        if (!followSource) return fixed;
        return source > 0 ? source : fallback;
    }
    void step(bool up) {
        followSource = false;
        fixed = std::clamp(up ? std::floor(fixed) + 1 : std::ceil(fixed) - 1, minimum, maximum);
    }
};

class PlayerSettings {
public:
    PlayerSettings();
    explicit PlayerSettings(const std::filesystem::path &root);
    hevc::Backend decoder() const;
    PlaybackFps frameRate() const;
    void saveDecoder(hevc::Backend backend) const;
    void saveFrameRate(const PlaybackFps &fps) const;

private:
    std::filesystem::path file_;
    std::wstring read(const wchar_t *key) const;
    void write(const wchar_t *key, const wchar_t *value) const;
};
