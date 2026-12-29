#include "network.h"
#include <cstdio>
#include <stdexcept>

namespace {
unsigned number(const std::wstring &value, unsigned limit) {
    size_t end = 0;
    const auto n = std::stoul(value, &end);
    if (!n || end != value.size() || n > limit) throw std::runtime_error("Invalid numeric option");
    return n;
}
}

int wmain(int argc, wchar_t **argv) try {
    net::Endpoint to;
    std::filesystem::path path;
    std::optional<double> fps;
    size_t frames = 0;
    bool legacy = false;
    unsigned retries = 0;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--udp") to.udp = true;
        else if (arg == L"--tcp") to.udp = false;
        else if (arg == L"--hvs1") legacy = true;
        else if (arg == L"--retry" && i + 1 < argc) retries = number(argv[++i], 1000);
        else if (arg == L"--host" && i + 1 < argc) to.address = argv[++i];
        else if (arg == L"--port" && i + 1 < argc) to.port = uint16_t(number(argv[++i], 65535));
        else if (arg == L"--frames" && i + 1 < argc) frames = number(argv[++i], UINT32_MAX);
        else if (arg == L"--fps" && i + 1 < argc) {
            size_t n = 0;
            const std::wstring value = argv[++i];
            fps = std::stod(value, &n);
            if (n != value.size()) throw std::runtime_error("Invalid fps");
        } else if (arg == L"-i" && i + 1 < argc) path = argv[++i];
        else throw std::runtime_error("Invalid arguments. Run stream_send.exe for usage.");
    }
    if (path.empty()) {
        std::puts("stream_send.exe -i video.h265 [--tcp|--udp] [--host 127.0.0.1] [--port 9000] "
                  "[--fps N (0 = unlimited)] [--frames N] [--retry N] [--hvs1]");
        return 2;
    }
    const hevc::Stream input(path);
    const auto rate = fps.value_or(input.sequence().fps > 0 ? input.sequence().fps : 25);
    if (!frames) frames = input.size();
    std::printf("%s %ls:%u codec=%s frames=%zu fps=%.3f\n", to.udp ? "UDP" : "TCP",
                to.address.c_str(), unsigned(to.port), input.sequence().codec == hevc::Codec::AVC ?
                "H.264" : "H.265", frames, rate);
    if (to.udp && retries) throw std::runtime_error("--retry requires TCP");
    net::sendStream(to, input, rate, frames, legacy, retries);
    std::printf("sent=%zu\n", frames);
    return 0;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Send failed: %s\n", e.what());
    return 1;
}
