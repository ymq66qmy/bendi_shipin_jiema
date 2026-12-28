#include "settings.h"
#include <cstdio>
#include <stdexcept>
#include <windows.h>

namespace fs = std::filesystem;
using hevc::Backend;

static void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

int wmain() try {
    const auto root = fs::temp_directory_path() / (L"HEVC 设置 " + std::to_wstring(GetCurrentProcessId())
                                                   + L"-" + std::to_wstring(GetTickCount64()));
    require(fs::create_directory(root), "Cannot create isolated settings directory");
    const auto file = root / L"HiSiHevcPlayer" / L"settings.ini";
    PlayerSettings settings(root);
    const auto first = settings.frameRate();
    require(settings.decoder() == Backend::HiSi && !first.followSource && first.fixed == 25,
            "Wrong first-run defaults");
    require(!fs::exists(file), "Reading settings should not write anything");

    settings.saveDecoder(Backend::FFmpeg);
    for (double value : PlaybackFps::presets) {
        settings.saveFrameRate({value, false});
        auto fps = PlayerSettings(root).frameRate();
        require(!fps.followSource && fps.fixed == value, "Lost exact fixed frame rate");
        settings.saveFrameRate({value, true});
        fps = PlayerSettings(root).frameRate();
        require(fps.followSource && fps.fixed == value && fps.effective(0) == 25 && fps.effective(48) == 48,
                "Did not restore automatic mode and previous fixed rate");
    }
#ifdef WITH_FFMPEG
    require(PlayerSettings(root).decoder() == Backend::FFmpeg, "Did not restore FFmpeg");
    settings.saveDecoder(Backend::FFmpegPlain);
    require(PlayerSettings(root).decoder() == Backend::FFmpegPlain, "Did not restore plain FFmpeg");
    settings.saveDecoder(Backend::FFmpeg);
    require(PlayerSettings(root).decoder() == Backend::FFmpeg, "Lost CPU auto mode after plain FFmpeg");
    for (const auto &gpu : hevc::gpuAdapters()) {
        if (!gpu.supports()) continue;
        const Backend hardware{Backend::D3D11, gpu.index};
        settings.saveDecoder(hardware);
        require(PlayerSettings(root).decoder() == hardware, "Wrong GPU restored");
        const Backend hybrid{Backend::Hybrid, gpu.index};
        settings.saveDecoder(hybrid);
        require(PlayerSettings(root).decoder() == hybrid, "Hybrid mode lost its GPU");
    }
    for (const auto &choice : hevc::gpuChoices()) {
        if (choice.adapters.size() < 2) continue;
        settings.saveDecoder(choice);
        require(PlayerSettings(root).decoder() == choice, "Multi-GPU selection lost");
        break;
    }
    require(WritePrivateProfileStringW(L"Playback", L"Decoder", L"gpu", file.c_str()), "Cannot save GPU mode");
    require(WritePrivateProfileStringW(L"Playback", L"Adapter", L"removed", file.c_str()), "Cannot save adapter");
    require(PlayerSettings(root).decoder() == Backend::FFmpeg, "Missing GPU should use FFmpeg CPU");
#else
    require(PlayerSettings(root).decoder() == Backend::HiSi, "Failed to fall back to HiSi");
#endif
    settings.saveDecoder(Backend::HiSi);
    require(PlayerSettings(root).decoder() == Backend::HiSi && PlayerSettings(root).frameRate().followSource,
            "Decoder change affected frame rate mode");

    require(WritePrivateProfileStringW(L"Playback", L"Decoder", L"bad", file.c_str()), "Cannot write test decoder");
    require(WritePrivateProfileStringW(L"Playback", L"FpsMode", L"bad", file.c_str()), "Cannot write test mode");
    for (auto invalid : {L"0", L"241", L"60fps", L"nan", L""}) {
        require(WritePrivateProfileStringW(L"Playback", L"FixedFps", invalid, file.c_str()), "Cannot write test fps");
        const auto fps = PlayerSettings(root).frameRate();
        require(settings.decoder() == Backend::HiSi && !fps.followSource && fps.fixed == 25,
                "Invalid preference did not fall back to default");
    }
    fs::remove(file);
    fs::remove(file.parent_path());
    fs::remove(root);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
