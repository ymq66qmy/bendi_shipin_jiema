#include "settings.h"

#include <cstdlib>
#include <cwchar>
#include <limits>
#include <windows.h>

namespace {
std::filesystem::path localAppData() {
    const auto *root = _wgetenv(L"LOCALAPPDATA");
    return root ? root : L"";
}
} // namespace

PlayerSettings::PlayerSettings() : PlayerSettings(localAppData()) {}

PlayerSettings::PlayerSettings(const std::filesystem::path &root) {
    if (root.is_absolute()) file_ = root / L"HiSiHevcPlayer" / L"settings.ini";
}

std::wstring PlayerSettings::read(const wchar_t *key) const {
    if (file_.empty()) return {};
    wchar_t value[256]{};
    const auto n = GetPrivateProfileStringW(L"Playback", key, L"", value, std::size(value), file_.c_str());
    return n < std::size(value) - 1 ? value : L"";
}

void PlayerSettings::write(const wchar_t *key, const wchar_t *value) const {
    if (file_.empty()) return;
    std::error_code error;
    std::filesystem::create_directories(file_.parent_path(), error);
    if (error || !WritePrivateProfileStringW(L"Playback", key, value, file_.c_str()))
        OutputDebugStringW(L"HEVC player: could not save settings.\n");
}

hevc::Backend PlayerSettings::decoder() const {
#ifdef WITH_FFMPEG
    const auto mode = read(L"Decoder");
    if (mode == L"ffmpeg" || mode == L"ffmpeg-plain" || mode == L"gpu") {
        try {
            hevc::backendVersion(hevc::Backend::FFmpeg);
            if (mode == L"ffmpeg-plain") return hevc::Backend::FFmpegPlain;
            if (mode == L"gpu") {
                const auto id = read(L"Adapter");
                for (const auto &gpu : hevc::gpuAdapters())
                    if (gpu.id == id && gpu.supports()) return {hevc::Backend::D3D11, gpu.index};
            }
            return hevc::Backend::FFmpeg;
        } catch (const std::exception &) {
            // The optional runtime can be restored later. Keep the saved preference.
        }
    }
#endif
    return hevc::Backend::HiSi;
}

PlaybackFps PlayerSettings::frameRate() const {
    PlaybackFps fps;
    fps.followSource = read(L"FpsMode") == L"source";
    const auto value = read(L"FixedFps");
    wchar_t *end = nullptr;
    const double fixed = std::wcstod(value.c_str(), &end);
    if (!*end && fixed >= fps.minimum && fixed <= fps.maximum) fps.fixed = fixed;
    return fps;
}

void PlayerSettings::saveDecoder(hevc::Backend backend) const {
    if (backend.gpu()) {
        if (const auto *gpu = hevc::gpuAdapter(backend.adapter)) {
            write(L"Adapter", gpu->id.c_str());
            write(L"Decoder", L"gpu");
        }
        return;
    }
    write(L"Decoder", backend == hevc::Backend::FFmpegPlain ? L"ffmpeg-plain" :
                      backend == hevc::Backend::FFmpeg ? L"ffmpeg" : L"hisi");
}

void PlayerSettings::saveFrameRate(const PlaybackFps &fps) const {
    // Keep the exact fractional preset even while following the current stream.
    wchar_t value[32]{};
    std::swprintf(value, std::size(value), L"%.*g", std::numeric_limits<double>::max_digits10, fps.fixed);
    write(L"FixedFps", value);
    write(L"FpsMode", fps.followSource ? L"source" : L"fixed");
}
