#include "player.h"
#include "network_dialog.h"

#include <cmath>
#include <commdlg.h>
#include <dwmapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

using A = Action;
using S = State;

Box Layout::bounds(A a) const {
    const int c = w / 2, y = baseline();
    const int left = std::min(226, c - 282), topY = y - 284;
    const int panelX = w - 768;
    if (a >= A::FirstGpu) return {panelX + 8, gpuTop + int(gpuRow(a)) * 54, 354, 50};
    for (size_t i = 0; i < std::size(cpuChoices); ++i)
        if (a == cpuChoices[i].action) return {panelX + 8, cpuTop + int(i) * 40, 354, 38};
    if (a >= A::FirstPreset && a <= A::LastPreset) {
        const int i = int(a) - int(A::FirstPreset);
        return {left + 13 + (i % 4) * 68, topY + 88 + (i / 4) * 36, 62, 30};
    }
    switch (a) {
        case A::Fps:       return {left, y - 18, 142, 36};
        case A::FpsPanel:  return {left, topY, 292, 254};
        case A::FixedFps:  return {left + 8, topY + 40, 276, 40};
        case A::FpsDown:   return {left + 139, topY + 44, 32, 32};
        case A::FpsUp:     return {left + 248, topY + 44, 32, 32};
        case A::SourceFps: return {left + 8, topY + 206, 276, 40};
        case A::Decoder:  return {w - 576, 14, 178, 36};
        case A::DecoderPanel: return {panelX, 56, 370, gpuTop - 48 + int(std::max<size_t>(1, gpuRows())) * 54};
        case A::Open:     return {w - 256, 14, 112, 36};
        case A::Network:  return {w - 380, 14, 112, 36};
        case A::SaveRaw:  return {w - 418, h - bottom + 10, 150, 35};
        case A::SaveStream: return {w - 260, h - bottom + 10, 150, 35};
        case A::Folder:   return {w - 102, h - bottom + 10, 78, 35};
        case A::Replay:   return {w - 144, h - bottom + 10, 120, 35};
        case A::Info:     return {w - 132, 14, 108, 36};
        case A::Measure:  return {w - 122, top + 73 + 7 * infoGap(), 102, 28};
        case A::Select:   return {c - 78, middle() + 65, 156, 44};
        case A::Timeline: return {26, h - bottom + 8, w - 52, 24};
        case A::Play:     return {c - 25, y - 25, 50, 50};
        case A::Back:     return {c - 80, y - 20, 40, 40};
        case A::Forward:  return {c + 40, y - 20, 40, 40};
        case A::Stop:     return {c - 128, y - 20, 40, 40};
        case A::Slower:   return {w - 216, y - 18, 36, 36};
        case A::Rate:     return {w - 180, y - 18, 62, 36};
        case A::Faster:   return {w - 118, y - 18, 36, 36};
        case A::Full:     return {w - 64, y - 20, 40, 40};
        default:          return {};
    }
}

Player::Player(HWND window) : hwnd(window), playback(window) {
    PWSTR videos = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Videos, KF_FLAG_DONT_VERIFY, nullptr, &videos))) {
        directory = std::filesystem::path(videos) / L"播放器采集";
        CoTaskMemFree(videos);
    } else {
        directory = std::filesystem::current_path() / L"播放器采集";
    }
    dpi = GetDpiForWindow(hwnd) / 96.0;
    DragAcceptFiles(hwnd, TRUE);
}

void Player::schedule() const {
    if (state == S::Playing) SetTimer(hwnd, 1, network ? 100 : 10, nullptr);
    else KillTimer(hwnd, 1);
}

Layout Player::layout() const {
    RECT r{};
    GetClientRect(hwnd, &r);
    return {int(std::round(r.right / dpi)), int(std::round(r.bottom / dpi)),
            frame && frame->backend.mode == hevc::Backend::Hybrid, codec()};
}

bool Player::available(const hevc::Backend &choice) const {
    if (frame && frame->filmGrain && choice.gpu()) return false;
    return choice.supports(frame ? frame->depth : 0, codec()) && (!frame || frame->groups >= choice.lanes());
}

A Player::hit(int x, int y) const {
    auto l = layout();
    if (l.bounds(A::Network).contains(x, y)) return A::Network;
    if (network) {
        if (replaying() && l.bounds(A::Replay).contains(x, y)) return A::Replay;
        if (recorder && state == S::Playing)
            for (A a : {A::SaveRaw, A::SaveStream, A::Folder})
                if (l.bounds(a).contains(x, y)) return a;
        for (A a : {A::Open, A::Full, A::Info})
            if ((a != A::Info || frame) && l.bounds(a).contains(x, y)) return a;
        return A::None;
    }
#ifdef WITH_FFMPEG
    if (l.bounds(A::Decoder).contains(x, y)) return A::Decoder;
    if (decoderMenu && l.bounds(A::DecoderPanel).contains(x, y)) {
        for (const auto &choice : cpuChoices)
            if (l.bounds(choice.action).contains(x, y)) return available(choice.backend) ? choice.action : A::DecoderPanel;
        for (size_t i = 0; i < l.gpuRows(); ++i) {
            if (!l.bounds(gpuAction(i)).contains(x, y)) continue;
            if (available(hevc::gpuChoices(codec())[gpuOffset + i])) return gpuAction(i);
        }
        return A::DecoderPanel;
    }
#endif
    if (l.bounds(A::Fps).contains(x, y)) return A::Fps;
    if (frame && info && l.fitsInfo() && !waiting && l.bounds(A::Measure).contains(x, y))
        return A::Measure;
    if (fpsMenu && l.bounds(A::FpsPanel).contains(x, y)) {
        for (A a : {A::FpsDown, A::FpsUp, A::FixedFps, A::SourceFps})
            if (l.bounds(a).contains(x, y)) return a;
        for (size_t i = 0; i < PlaybackFps::presets.size(); ++i)
            if (l.bounds(presetAction(i)).contains(x, y)) return presetAction(i);
        return A::FpsPanel;
    }
    for (A a : {A::Open, A::Full, A::Select, A::Info, A::Timeline, A::Stop,
                A::Play, A::Back, A::Forward, A::Slower, A::Rate, A::Faster}) {
        if (a == A::Select && (frame || waiting)) continue;
        if (!frame && a != A::Select && a != A::Open && a != A::Full) continue;
        if (l.bounds(a).contains(x, y)) return a;
    }
    return A::None;
}

size_t Player::position(int x) const {
    const Box b = layout().bounds(A::Timeline);
    const double fraction = std::clamp(double(x - b.x) / b.w, 0.0, 1.0);
    return frame ? size_t(std::llround(fraction * (frame->total - 1))) : 0;
}

void Player::title() const {
    std::wstring caption = L"视频播放器";
    if (network) caption = (replaying() ? L"原始数据回放" : endpoint.label()) + L"  —  " + caption;
    if (!path.empty()) caption = path.filename().wstring() + L"  —  " + caption;
    SetWindowTextW(hwnd, caption.c_str());
}

void Player::requestFrame(bool reopen, bool measure) {
    waiting = true;
    measuring = measure;
    measureFailed = false;
    lastSecond = {};
    playback.request(path, target, reopen, backend, measure);
}

void Player::open(const std::filesystem::path &file, bool raw) {
    if (file.empty()) return;
    if (raw || !_wcsicmp(file.extension().c_str(), L".vraw")) return startNetwork(file);
    recorder.reset();
    saving = {};
    network = false;
    path = file;
    backend = preferred;
    gpuOffset = 0;
    state = S::Playing;
    fpsMenu = false;
    decoderMenu = false;
    notice.clear();
    target = 0;
    dragging = false;
    failure.clear();
    frame.reset();
    title();
    requestFrame(true);
    schedule();
    update();
}

void Player::switchDecoder(hevc::Backend selected) {
    if (!available(selected)) return;
    decoderMenu = false;
    update();
    if (backend == selected) {
        preferred = backend;
        settings.saveDecoder(backend);
        return;
    }
    try {
        // Check the optional runtime before discarding a working queue.
        hevc::backendVersion(selected);
    } catch (const std::exception &) {
        MessageBoxW(hwnd, L"无法加载 FFmpeg，请检查程序旁的 ffmpeg 目录。当前解码器保持不变。",
                    L"解码器不可用", MB_OK | MB_ICONWARNING);
        return;
    }
    preferred = backend = selected;
    notice.clear();
    settings.saveDecoder(backend);
    if (!path.empty()) {
        if (state == S::Failed) {
            open(path);
            return;
        }
        requestFrame();
    }
    update();
}

void Player::cycleDecoder() {
    for (size_t i = 1; i < std::size(cpuChoices); ++i)
        if (backend == cpuChoices[i - 1].backend) return switchDecoder(cpuChoices[i].backend);
    bool nextChoice = !backend.gpu();
    for (const auto &choice : hevc::gpuChoices(codec())) {
        if (nextChoice && available(choice)) return switchDecoder(choice);
        if (backend == choice) nextChoice = true;
    }
    switchDecoder(available(hevc::Backend::HiSi) ? hevc::Backend::HiSi : hevc::Backend::FFmpeg);
}

void Player::showNotice(const wchar_t *text) {
    notice = text;
    SetTimer(hwnd, 2, 4500, nullptr);
    update();
}

void Player::choose() {
    wchar_t file[32768]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
#ifdef WITH_FFMPEG
    ofn.lpstrFilter = L"所有支持的文件\0*.vraw;*.h264;*.avc;*.264;*.h265;*.hevc;*.265;*.ivf;*.obu;*.av1\0"
                      L"原始数据（TCP / UDP）\0*.vraw\0纯码流（H.264 / H.265 / AV1）\0*.h264;*.avc;*.264;*.h265;*.hevc;*.265;*.obu;*.av1\0"
                      L"AV1 (IVF / OBU)\0*.ivf;*.obu;*.av1\0所有文件\0*.*\0";
#else
    ofn.lpstrFilter = L"所有支持的文件\0*.vraw;*.h265;*.hevc;*.265\0原始数据（TCP / UDP）\0*.vraw\0"
                      L"纯码流（H.265）\0*.h265;*.hevc;*.265\0所有文件\0*.*\0";
#endif
    ofn.lpstrFile = file;
    ofn.nMaxFile = std::size(file);
    ofn.lpstrTitle = L"打开原始数据或纯码流";
    if (network) ofn.lpstrInitialDir = directory.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;
    if (GetOpenFileNameW(&ofn)) open(file, ofn.nFilterIndex == 2);
}

struct CaptureSetup {
    net::Endpoint endpoint;
    std::filesystem::path directory;
    bool raw = false, stream = false;
};

static void chooseFolder(HWND dialog) {
    IFileOpenDialog *picker = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&picker)))) {
        MessageBoxW(dialog, L"无法打开选择器，请直接填写保存目录。", L"保存目录", MB_ICONWARNING);
        return;
    }
    picker->SetOptions(FOS_PICKFOLDERS | FOS_PATHMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR);
    picker->SetTitle(L"选择采集数据保存目录");
    IShellItem *folder = nullptr;
    if (SUCCEEDED(picker->Show(dialog)) && SUCCEEDED(picker->GetResult(&folder))) {
        PWSTR name = nullptr;
        if (SUCCEEDED(folder->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
            SetDlgItemTextW(dialog, IDC_SAVE_DIR, name);
            CoTaskMemFree(name);
        }
        folder->Release();
    }
    picker->Release();
}

static INT_PTR CALLBACK networkDialog(HWND dialog, UINT msg, WPARAM key, LPARAM data) {
    if (msg == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, data);
        const auto &setup = *reinterpret_cast<const CaptureSetup *>(data);
        const auto &ep = setup.endpoint;
        SetDlgItemTextW(dialog, IDC_SAVE_DIR, setup.directory.c_str());
        for (const auto *name : {L"TCP  ·  监听连接", L"UDP  ·  接收数据报"})
            SendDlgItemMessageW(dialog, IDC_PROTOCOL, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        SendDlgItemMessageW(dialog, IDC_PROTOCOL, CB_SETCURSEL, ep.udp, 0);
        SetDlgItemTextW(dialog, IDC_ADDRESS, ep.address.c_str());
        SetDlgItemInt(dialog, IDC_PORT, ep.port, FALSE);
        return TRUE;
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(key) == IDC_PICK_DIR) {
        chooseFolder(dialog);
        return TRUE;
    }
    if (LOWORD(key) == IDCANCEL) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (LOWORD(key) != IDOK) return FALSE;
    wchar_t ip[32]{};
    GetDlgItemTextW(dialog, IDC_ADDRESS, ip, int(std::size(ip)));
    const auto port = GetDlgItemInt(dialog, IDC_PORT, nullptr, FALSE);
    if (!net::validAddress(ip) || !port || port > 65535) {
        MessageBoxW(dialog, L"请输入有效的本机 IPv4 地址和 1 到 65535 之间的端口。",
                    L"检查采集设置", MB_OK | MB_ICONWARNING);
        return TRUE;
    }
    auto &setup = *reinterpret_cast<CaptureSetup *>(GetWindowLongPtrW(dialog, DWLP_USER));
    wchar_t directory[32768]{};
    GetDlgItemTextW(dialog, IDC_SAVE_DIR, directory, int(std::size(directory)));
    setup.raw = IsDlgButtonChecked(dialog, IDC_SAVE_RAW) == BST_CHECKED;
    setup.stream = IsDlgButtonChecked(dialog, IDC_SAVE_STREAM) == BST_CHECKED;
    if ((directory[0] || setup.raw || setup.stream) && !std::filesystem::path(directory).is_absolute()) {
        MessageBoxW(dialog, L"请填写完整的保存目录。", L"检查采集设置", MB_ICONWARNING);
        return TRUE;
    }
    if (directory[0]) setup.directory = directory;
    auto &ep = setup.endpoint;
    ep.udp = SendDlgItemMessageW(dialog, IDC_PROTOCOL, CB_GETCURSEL, 0, 0) == 1;
    ep.address = ip;
    ep.port = uint16_t(port);
    EndDialog(dialog, IDOK);
    return TRUE;
}

void Player::chooseNetwork() {
    CaptureSetup setup{endpoint, directory};
    const auto result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_NETWORK),
                                        hwnd, networkDialog, reinterpret_cast<LPARAM>(&setup));
    if (result == -1) showNotice(L"无法打开网口采集设置");
    if (result != IDOK) return;
    endpoint = setup.endpoint;
    directory = setup.directory;
    try {
        recorder = std::make_shared<video::Recorder>(directory, endpoint.udp);
    } catch (const std::exception &) {
        showNotice(L"无法启动保存线程");
        return;
    }
    recorder->set(setup.raw, setup.stream);
    saving = recorder->status();
    startNetwork();
}

void Player::startNetwork(const std::filesystem::path &recording) {
    path = recording;
    if (!path.empty()) {
        recorder.reset();
        saving = {};
    }
    frame.reset();
    network = true;
    live = {};
    live.replay = replaying();
    state = S::Playing;
    waiting = true;
    measuring = measureFailed = dragging = decoderMenu = fpsMenu = false;
    gpuOffset = target = 0;
    lastSecond = {};
    failure.clear();
    notice.clear();
    backend = preferred;
    if (backend.combined()) {
        backend = hevc::Backend::FFmpeg;
        showNotice(L"网口采集使用单通道，本次使用 FFmpeg CPU");
    }
    if (replaying()) playback.replay(path, backend);
    else playback.listen(endpoint, backend, net::defaultProtocol, recorder);
    title();
    schedule();
    update();
}

void Player::stopNetwork() {
    playback.stop();
    recorder.reset();
    saving = {};
    path.clear();
    network = waiting = false;
    state = S::Empty;
    backend = preferred;
    notice.clear();
    failure.clear();
    frame.reset();
    lastSecond = {};
    title();
    schedule();
    update();
}

void Player::tickNetwork() {
    if (state != S::Playing) return;
    live = playback.liveStatus();
    if (recorder) {
        auto status = recorder->status();
        if (!status.error.empty() && status.error != saving.error) showNotice(status.error.c_str());
        saving = std::move(status);
    }
    lastSecond = playback.lastSecond();
    if (playback.take(frame)) {
        waiting = false;
        if (backend != frame->backend) {
            backend = frame->backend;
            showNotice(backend == preferred ? L"已恢复首选解码器" : L"所选解码器不支持当前码流，本次使用 FFmpeg CPU");
        }
    }
    const auto error = playback.error();
    if (!error.empty()) {
        failure = L"采集失败  ·  " + std::wstring(error.begin(), error.end());
        if (error.find("bind failed") == 0) failure = L"监听失败，请检查本机地址和端口占用";
        if (replaying()) failure = L"无法回放，请检查原始数据文件是否完整";
        if (error.find("FFmpeg") != std::string::npos && !frame) failure = L"无法解码，请检查 FFmpeg 支持和运行库";
        state = S::Failed;
        waiting = false;
        schedule();
    } else if (live.finished) {
        state = S::Ended;
        waiting = false;
        schedule();
    }
    update();
}

void Player::seek(size_t index) {
    if (!frame) return;
    target = std::min(index, frame->total - 1);
    if (state == S::Ended || (state == S::Stopped && target)) state = S::Paused;
    requestFrame();
    update();
}

Player::Clock::duration Player::interval() const {
    return std::chrono::duration_cast<Clock::duration>(
        std::chrono::duration<double>(1.0 / (fps() * rates[rate])));
}

void Player::selectFps(A a) {
    const double previous = fps();
    const auto previousSetting = frameRate;
    if (a == A::Fps) {
        fpsMenu = !fpsMenu;
    } else if (a == A::FpsUp || a == A::FpsDown) {
        frameRate.step(a == A::FpsUp);
    } else if (a != A::FpsPanel) {
        frameRate.followSource = a == A::SourceFps;
        if (a >= A::FirstPreset && a <= A::LastPreset)
            frameRate.fixed = PlaybackFps::presets[int(a) - int(A::FirstPreset)];
        fpsMenu = false;
    }
    // A mode change matters even if both modes currently give the same fps.
    if (previousSetting.followSource != frameRate.followSource || previousSetting.fixed != frameRate.fixed)
        settings.saveFrameRate(frameRate);
    // Change the presentation clock without restarting the decoder or seeking.
    if (fps() != previous && state == S::Playing) next = Clock::now() + interval();
    update();
}

void Player::tick() {
    if (network) return tickNetwork();
    if (dragging || (!waiting && state != S::Playing)) return;
    if (state == S::Playing && !measuring) {
        const auto sample = playback.lastSecond();
        if (lastSecond != sample) {
            lastSecond = sample;
            update();
        }
    }
    const auto now = Clock::now();
    if (!waiting && now < next) return;
    if (!waiting && frame && frame->index + 1 == frame->total) {
        state = S::Ended;
        schedule();
        update();
        return;
    }
    bool changed = false;
    do {
        const auto previousCodec = codec();
        if (!playback.take(frame)) {
            bool retryOnCpu = false;
            if (const auto error = playback.error(&retryOnCpu); !error.empty()) {
                if (retryOnCpu) {
                    backend = hevc::Backend::FFmpeg;
                    requestFrame();
                    showNotice(L"所选解码方式不可用，已切换至 FFmpeg CPU");
                    return;
                }
                failure = L"无法解码此文件";
                notice.clear();
                if (error.find("Cannot open") != std::string::npos) failure = L"无法打开文件";
                state = S::Failed;
                schedule();
                frame.reset();
                waiting = false;
                measuring = false;
                update();
            }
            break;
        }
        if (previousCodec != codec()) {
            decoderMenu = false;
            gpuOffset = 0;
        }
        if (frame->backend != backend) {
            backend = frame->backend;
            showNotice(frame->filmGrain ? L"AV1 胶片颗粒使用 FFmpeg CPU 解码" :
                       frame->codec == hevc::Codec::AV1 ? L"本次 AV1 使用 FFmpeg CPU 解码" :
                       L"海思库只支持 H.265，本次 H.264 使用 FFmpeg");
        }
        changed = true;
        if (measuring) {
            measureFailed = !frame->measuredFps.has_value();
            measuring = false;
        }
        if (waiting || now - next > std::chrono::milliseconds(150)) next = now;
        waiting = false;
        target = frame->index;
        next += interval();
    } while (state == S::Playing && next <= now && frame->index + 1 < frame->total);
    if (changed) update();
}

void Player::toggleFull() {
    if (!full) {
        placement.length = sizeof(placement);
        GetWindowPlacement(hwnd, &placement);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
        const auto &r = monitor.rcMonitor;
        SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
        SetWindowPlacement(hwnd, &placement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    full = !full;
    update();
}

void Player::invoke(A a) {
    if (a == A::Network) {
        if (replaying()) return stopNetwork();
        if (network && state == S::Playing) return stopNetwork();
        return chooseNetwork();
    }
    if (network) {
        if (replaying() && (a == A::Replay || (a == A::Play && state == S::Ended)))
            return startNetwork(path);
        if (recorder && a == A::Folder) {
            std::error_code ec;
            std::filesystem::create_directories(directory, ec);
            if (ec || INT_PTR(ShellExecuteW(hwnd, L"open", directory.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
                showNotice(L"无法打开保存目录，请检查路径和权限");
            return;
        }
        if (recorder && state == S::Playing && (a == A::SaveRaw || a == A::SaveStream)) {
            const auto current = recorder->status();
            recorder->set(current.raw != (a == A::SaveRaw), current.stream != (a == A::SaveStream));
            saving = recorder->status();
            update();
            return;
        }
        if (a == A::Stop) return stopNetwork();
        if (a != A::Open && a != A::Info && a != A::Full) return;
    }
    if (a == A::Decoder) {
        fpsMenu = false;
        decoderMenu = !decoderMenu;
        gpuOffset = 0;
        if (decoderMenu && backend.gpu()) {
            const auto &gpus = hevc::gpuChoices(codec());
            const auto rows = layout().gpuRows();
            for (size_t i = rows; i < gpus.size(); ++i)
                if (gpus[i] == backend) gpuOffset = i + 1 - rows;
        }
        update();
        return;
    }
    if (a >= A::FirstGpu) {
        const auto i = gpuOffset + gpuRow(a);
        const auto &gpus = hevc::gpuChoices(codec());
        if (i < gpus.size() && available(gpus[i])) switchDecoder(gpus[i]);
        return;
    }
    if (a >= A::Fps && a <= A::LastPreset) return selectFps(a);
    for (const auto &choice : cpuChoices)
        if (a == choice.action) return switchDecoder(choice.backend);
    if (a == A::Open || a == A::Select) return choose();
    if (a == A::Full) return toggleFull();
    if (!frame) return;
    const size_t step = size_t(std::max(1.0, std::round(fps() * 5)));
    switch (a) {
        case A::Measure:
            if (!waiting) requestFrame(false, true);
            break;
        case A::Play:
            if (state == S::Playing) state = S::Paused;
            else {
                if (state == S::Ended) seek(0);
                playback.resetRate();
                lastSecond = {};
                state = S::Playing;
                next = Clock::now();
            }
            break;
        case A::Stop: state = S::Stopped; seek(0); break;
        case A::Back: seek(target > step ? target - step : 0); break;
        case A::Forward: seek(target + step); break;
        case A::Slower: rate = std::max(0, rate - 1); break;
        case A::Faster: rate = std::min(int(rates.size()) - 1, rate + 1); break;
        case A::Rate: rate = 3; break;
        case A::Info: info = !info; break;
        default: break;
    }
    if (a == A::Slower || a == A::Faster || a == A::Rate) next = Clock::now();
    schedule();
    update();
}

LRESULT Player::handle(UINT message, WPARAM key, LPARAM data) {
    switch (message) {
        case WM_TIMER:
            if (key == 2) {
                KillTimer(hwnd, 2);
                notice.clear();
                update();
                return 0;
            }
            [[fallthrough]];
        case Playback::ready: tick(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            paint(dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_PRINTCLIENT: paint(reinterpret_cast<HDC>(key)); return 0;
        case WM_SIZE: decoderMenu = false; gpuOffset = 0; update(); return 0;
        case WM_KILLFOCUS:
            fpsMenu = false;
            decoderMenu = false;
            hover = A::None;
            update();
            return 0;
        case WM_GETMINMAXINFO: {
            auto &pt = reinterpret_cast<MINMAXINFO *>(data)->ptMinTrackSize;
            pt = {LONG(820 * dpi), LONG(596 * dpi)};
            return 0;
        }
        case WM_DPICHANGED: {
            dpi = HIWORD(key) / 96.0;
            const auto &r = *reinterpret_cast<RECT *>(data);
            SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER);
            return 0;
        }
        case WM_DROPFILES: {
            auto drop = reinterpret_cast<HDROP>(key);
            wchar_t file[32768]{};
            DragQueryFileW(drop, 0, file, std::size(file));
            DragFinish(drop);
            open(file);
            return 0;
        }
        case WM_KEYDOWN:
            if (decoderMenu) {
                decoderMenu = false;
                update();
                if (key == VK_ESCAPE) return 0;
            }
            if (key == 'R') {
                if (!(data & (1L << 30))) invoke(A::Fps);
                return 0;
            }
            if (fpsMenu) {
                switch (key) {
                    case VK_UP:    invoke(A::FixedFps); return 0;
                    case VK_DOWN:  invoke(A::SourceFps); return 0;
                    case VK_LEFT:  invoke(A::FpsDown); return 0;
                    case VK_RIGHT: invoke(A::FpsUp); return 0;
                    case VK_RETURN: case VK_ESCAPE: invoke(A::Fps); return 0;
                }
                fpsMenu = false;
                update();
            }
            switch (key) {
                case 'O': if (GetKeyState(VK_CONTROL) < 0) choose(); break;
                case 'N':
                    if (GetKeyState(VK_CONTROL) < 0 && !(data & (1L << 30))) invoke(A::Network);
                    break;
                case VK_SPACE: if (!(data & (1L << 30))) invoke(A::Play); break;
                case 'S': invoke(A::Stop); break;
                case 'I': invoke(A::Info); break;
#ifdef WITH_FFMPEG
                case 'D':
                    if (!network && !(data & (1L << 30))) cycleDecoder();
                    break;
#endif
                case VK_LEFT: invoke(A::Back); break;
                case VK_RIGHT: invoke(A::Forward); break;
                case VK_ADD: case VK_OEM_PLUS: invoke(A::Faster); break;
                case VK_SUBTRACT: case VK_OEM_MINUS: invoke(A::Slower); break;
                case '0': invoke(A::Rate); break;
                case 'F': case VK_F11: toggleFull(); break;
                case VK_ESCAPE: if (full) toggleFull(); break;
                default: break;
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(data) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, hover != A::None || dragging ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        case WM_MOUSEWHEEL:
            if (decoderMenu) {
                const auto end = hevc::gpuChoices(codec()).size() - layout().gpuRows();
                if (GET_WHEEL_DELTA_WPARAM(key) < 0) gpuOffset = std::min(end, gpuOffset + 1);
                else if (gpuOffset) --gpuOffset;
                pressed = A::None;
                update();
                return 0;
            }
            break;
        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&t);
            mouseX = int(std::lround(GET_X_LPARAM(data) / dpi));
            const auto a = hit(mouseX, int(std::lround(GET_Y_LPARAM(data) / dpi)));
            if (dragging || a != hover || a == A::Timeline) {
                hover = a;
                update();
            }
            return 0;
        }
        case WM_MOUSELEAVE: hover = A::None; update(); return 0;
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONDOWN: {
            mouseX = int(std::lround(GET_X_LPARAM(data) / dpi));
            const int y = int(std::lround(GET_Y_LPARAM(data) / dpi));
            pressed = hit(mouseX, y);
            if (pressed < A::Fps) fpsMenu = false;
            if ((pressed < A::Decoder || pressed > A::FFmpegPlain) && pressed < A::FirstGpu)
                decoderMenu = false;
            if (message == WM_LBUTTONDBLCLK && pressed == A::None && frame &&
                y > Layout::top && y < layout().h - Layout::bottom) {
                toggleFull();
                return 0;
            }
            dragging = pressed == A::Timeline;
            if (pressed != A::None) SetCapture(hwnd);
            update();
            return 0;
        }
        case WM_LBUTTONUP: {
            mouseX = int(std::lround(GET_X_LPARAM(data) / dpi));
            const auto a = pressed;
            const bool wasDragging = dragging;
            pressed = A::None;
            dragging = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            if (wasDragging) seek(position(mouseX));
            else if (a == hit(mouseX, int(std::lround(GET_Y_LPARAM(data) / dpi)))) invoke(a);
            return 0;
        }
        case WM_CAPTURECHANGED: dragging = false; pressed = A::None; update(); return 0;
        case WM_DESTROY: KillTimer(hwnd, 1); KillTimer(hwnd, 2); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, message, key, data);
}

static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
    auto *player = reinterpret_cast<Player *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!player) return DefWindowProcW(hwnd, message, w, l);
    return player->handle(message, w, l);
}

static int run(HINSTANCE instance, int show) {
    WNDCLASSW wc{};
    wc.hInstance = instance;
    wc.lpfnWndProc = windowProc;
    wc.lpszClassName = L"HevcPlayerWindow";
    wc.style = CS_DBLCLKS;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    if (!RegisterClassW(&wc)) return 1;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    const int w = std::min(int(area.right - area.left), MulDiv(1160, GetDpiForSystem(), 96));
    const int h = std::min(int(area.bottom - area.top), MulDiv(758, GetDpiForSystem(), 96));
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"视频播放器", WS_OVERLAPPEDWINDOW,
        (area.left + area.right - w) / 2, (area.top + area.bottom - h) / 2,
        w, h, nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    Player player(hwnd);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&player));
    int argc = 0;
    auto args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (args && argc > 1) {
        if (std::wstring(args[1]) == L"-i") {
            if (argc > 2) player.open(args[2]);
        } else player.open(args[1]);
    }
    LocalFree(args);
    ShowWindow(hwnd, show);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Gdiplus::GdiplusStartupInput startup;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &startup, nullptr) != Gdiplus::Ok) return 1;
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const int result = run(instance, show);
    if (SUCCEEDED(com)) CoUninitialize();
    Gdiplus::GdiplusShutdown(token);
    return result;
}
