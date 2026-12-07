#include "engine.hpp"

#include <WebView2.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wrl/client.h>
#include <wrl/event.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {
using namespace patch_ribbon;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT_PTR kMeterTimer = 1;
constexpr UINT_PTR kStateTimer = 2;
constexpr UINT kTrayId = 1001;
constexpr UINT kMenuOpen = 2001;
constexpr UINT kMenuSafeMute = 2002;
constexpr UINT kMenuQuit = 2003;
constexpr int kGlobalSafeMuteHotkeyId = 4001;

UINT gMsgTaskbarCreated = 0;
UINT gMsgShowExisting = 0;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

// Synthesize crisp 32x32 VFD Hardware icon (normal = Aqua Splash, muted = Warm Amber)
HICON createBrandIcon(bool mutedVariant) {
    constexpr int W = 32, H = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = W;
    bi.bV5Height = -H;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!colorBmp || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    auto* px = static_cast<std::uint32_t*>(bits);
    auto setPx = [&](int x, int y, std::uint32_t argb) {
        if (x >= 0 && x < W && y >= 0 && y < H) px[y * W + x] = argb;
    };

    const std::uint32_t accent = mutedVariant ? 0xFFD8A64Eu : 0xFF85CED1u;

    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float dx = std::max(0.0f, std::abs(x - 15.5f) - 10.5f);
            const float dy = std::max(0.0f, std::abs(y - 15.5f) - 10.5f);
            const float d = std::hypot(dx, dy);
            if (d <= 4.5f) {
                if (d >= 3.2f) setPx(x, y, accent);
                else setPx(x, y, 0xFF171615u);
            } else {
                setPx(x, y, 0x00000000u);
            }
        }
    }

    // Crisp 1-to-3 split-lane ribbon silhouette (Jury Winner #05, tuned for 16px & 32px tray legibility)
    auto drawSeg = [&](float x0, float y0, float x1, float y1, float r, std::uint32_t argb) {
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len2 = std::max(1e-4f, dx * dx + dy * dy);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                const float t = std::clamp(((x - x0) * dx + (y - y0) * dy) / len2, 0.0f, 1.0f);
                const float px = x0 + t * dx;
                const float py = y0 + t * dy;
                if (std::hypot(x - px, y - py) <= r) setPx(x, y, argb);
            }
        }
    };
    const float strokeR = 1.45f;
    // Incoming left stem splits diagonally into 3 crisp parallel right-hand lanes
    drawSeg(6.0f, 13.5f, 13.0f, 13.5f, strokeR, accent);
    drawSeg(13.0f, 13.5f, 18.0f, 8.5f, strokeR, accent);
    drawSeg(18.0f, 8.5f, 25.5f, 8.5f, strokeR, accent);

    drawSeg(13.5f, 15.5f, 25.5f, 15.5f, strokeR, accent);

    drawSeg(6.0f, 17.5f, 13.0f, 17.5f, strokeR, accent);
    drawSeg(13.0f, 17.5f, 18.0f, 22.5f, strokeR, accent);
    drawSeg(18.0f, 22.5f, 25.5f, 22.5f, strokeR, accent);

    HBITMAP maskBmp = CreateBitmap(W, H, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = colorBmp;
    ii.hbmMask = maskBmp;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(colorBmp);
    DeleteObject(maskBmp);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

// Exe-anchored UI lookup only (never falls back to arbitrary working directory!)
std::wstring locateUiFolder() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();
    std::filesystem::path packaged = exeDir / L"ui";
    std::error_code ec;
    if (std::filesystem::exists(packaged / L"index.html", ec)) {
        return std::filesystem::weakly_canonical(packaged, ec).wstring();
    }
    return packaged.wstring();
}

std::wstring webViewUserDataDir() {
    PWSTR localAppData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localAppData)) && localAppData) {
        dir = std::wstring(localAppData) + L"\\PatchRibbon\\WebView2";
        CoTaskMemFree(localAppData);
    } else {
        dir = L".\\WebView2";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

bool isTrustedOrigin(const std::wstring& uri) {
    return uri.rfind(L"https://patchribbon.local/", 0) == 0 || uri == L"https://patchribbon.local";
}

class HostWindow {
public:
    HostWindow()
        : iconNormal(createBrandIcon(false)),
          iconMuted(createBrandIcon(true)),
          engine(std::make_unique<RoutingEngine>()) {}
    ~HostWindow() {
        removeTrayIcon();
        if (iconNormal) DestroyIcon(iconNormal);
        if (iconMuted) DestroyIcon(iconMuted);
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            auto* self = static_cast<HostWindow*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<HostWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self ? self->handle(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    HWND hwnd{};
    HICON iconNormal{};
    HICON iconMuted{};

private:
    std::unique_ptr<RoutingEngine> engine;
    ComPtr<ICoreWebView2Environment> webViewEnv;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    bool uiReady = false;
    bool trayAdded = false;
    bool shownTrayNotice = false;
    bool quitting = false;
    bool hotkeyRegistered = false;
    bool meterTimerRunning = false;
    bool lastTrayMuted = false;
    int lastTrayLiveCount = -1;
    std::string lastStateJson;

    void applyDarkTitlebar() const {
        const BOOL dark = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        const COLORREF captionColor = RGB(0x24, 0x23, 0x20); // Brushed Basalt
        const COLORREF textColor = RGB(0xF3, 0xF0, 0xEA);    // Warm Bone
        DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &captionColor, sizeof(captionColor));
        DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &textColor, sizeof(textColor));
    }

    void addTrayIcon() {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayId;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = engine->isPanicMuted() ? iconMuted : iconNormal;
        wcscpy_s(nid.szTip, L"Patch Ribbon — Audio Patchbay");
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
            trayAdded = true;
            lastTrayMuted = engine->isPanicMuted();
            lastTrayLiveCount = -1;
        }
    }

    void updateTrayIndicator(int liveCount) {
        if (!trayAdded) return;
        const bool muted = engine->isPanicMuted();
        if (muted == lastTrayMuted && liveCount == lastTrayLiveCount) return;
        lastTrayMuted = muted;
        lastTrayLiveCount = liveCount;

        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayId;
        nid.uFlags = NIF_ICON | NIF_TIP;
        nid.hIcon = muted ? iconMuted : iconNormal;
        std::wstring tip = muted
            ? L"Patch Ribbon — SAFE MUTE ACTIVE"
            : (L"Patch Ribbon — " + std::to_wstring(liveCount) + L" live route(s)");
        wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void showFirstHideBalloon() {
        if (!trayAdded || shownTrayNotice) return;
        shownTrayNotice = true;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayId;
        nid.uFlags = NIF_INFO;
        wcscpy_s(nid.szInfoTitle, L"Patch Ribbon is still routing");
        wcscpy_s(nid.szInfo, L"Audio continues in the background. Click the tray icon to reopen, or right-click to Quit.");
        nid.dwInfoFlags = NIIF_INFO;
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }

    void removeTrayIcon() {
        if (!trayAdded) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        trayAdded = false;
    }

    void setForegroundVisible(bool visible) {
        if (visible) {
            ShowWindow(hwnd, SW_SHOW);
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            if (controller) controller->put_IsVisible(TRUE);
            startMeterTimer();
            pushState(true);
        } else {
            stopMeterTimer();
            if (controller) controller->put_IsVisible(FALSE);
            ShowWindow(hwnd, SW_HIDE);
            showFirstHideBalloon();
        }
    }

    void startMeterTimer() {
        if (!meterTimerRunning && controller) {
            SetTimer(hwnd, kMeterTimer, 16, nullptr);
            meterTimerRunning = true;
        }
    }

    void stopMeterTimer() {
        if (meterTimerRunning) {
            KillTimer(hwnd, kMeterTimer);
            meterTimerRunning = false;
        }
    }

    void showTrayMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, kMenuOpen, L"Open Patch Ribbon");
        AppendMenuW(menu, MF_STRING | (engine->isPanicMuted() ? MF_CHECKED : 0),
            kMenuSafeMute, L"Safe Mute (Ctrl+Alt+Shift+M)");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit Patch Ribbon");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (cmd == kMenuOpen) {
            setForegroundVisible(true);
        } else if (cmd == kMenuSafeMute) {
            engine->setPanicMute(!engine->isPanicMuted());
            pushState(true);
        } else if (cmd == kMenuQuit) {
            quitting = true;
            DestroyWindow(hwnd);
        }
    }

    void resizeWebView() const {
        if (!controller) return;
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        controller->put_Bounds(bounds);
    }

    bool verifyCurrentDocumentTrusted() const {
        if (!webview) return false;
        LPWSTR rawUri = nullptr;
        if (FAILED(webview->get_Source(&rawUri)) || !rawUri) return false;
        std::unique_ptr<wchar_t, TaskMemoryDeleter> uri(rawUri);
        return isTrustedOrigin(uri.get());
    }

    void postJson(const std::string& utf8) const {
        if (!webview || !uiReady || !verifyCurrentDocumentTrusted()) return;
        const std::wstring wide = toWide(utf8);
        webview->PostWebMessageAsJson(wide.c_str());
    }

    void pushPendingIcons() const {
        if (!webview || !uiReady) return;
        Json batch = engine->takePendingIconsJson();
        if (batch.isObject()) {
            Json env = Json::object();
            env["type"] = "icons";
            env["data"] = std::move(batch);
            postJson(env.dump());
        }
    }

    void pushState(bool force = false) {
        Json stateData = engine->getFullStateJson();
        stateData["globalHotkeyActive"] = hotkeyRegistered;
        int liveCount = 0;
        if (const auto* rArr = stateData.find("routes"); rArr && rArr->isArray()) {
            for (const auto& r : rArr->arr()) {
                if (const auto* s = r.find("state"); s && (s->asString() == "running" || s->asString() == "no_signal")) {
                    ++liveCount;
                }
            }
        }
        updateTrayIndicator(liveCount);

        if (!webview || !uiReady) return;
        pushPendingIcons();

        Json envelope = Json::object();
        envelope["type"] = "state";
        envelope["data"] = std::move(stateData);
        const std::string dumped = envelope.dump();
        if (!force && dumped == lastStateJson) return;
        lastStateJson = dumped;
        postJson(dumped);
    }

    void pushMeters() const {
        if (!webview || !uiReady || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return;
        Json envelope = Json::object();
        envelope["type"] = "meters";
        envelope["data"] = engine->getMetersJson();
        postJson(envelope.dump());
    }

    void handleWebMessage(const std::wstring& raw) {
        try {
            Json msg = Json::parse(toUtf8(raw));
            const auto* cmdVal = msg.find("cmd");
            if (!cmdVal || !cmdVal->isString()) return;
            const std::string cmd = cmdVal->asString();

            if (cmd == "ready") {
                uiReady = true;
                engine->resetIconDelivery();
                pushState(true);
                return;
            }
            if (cmd == "addRoute") {
                RouteConfig cfg;
                if (const auto* k = msg.find("sourceKind")) {
                    const auto ks = k->asString();
                    if (ks == "capture") cfg.sourceKind = SourceKind::CaptureDevice;
                    else if (ks == "system") cfg.sourceKind = SourceKind::SystemAudio;
                    else cfg.sourceKind = SourceKind::App;
                }
                if (const auto* v = msg.find("sourcePid")) cfg.sourcePid = static_cast<DWORD>(v->asUint());
                if (const auto* v = msg.find("sourceExe")) cfg.sourceExe = v->asWide();
                if (const auto* v = msg.find("sourceIdentityKey")) cfg.sourceIdentityKey = v->asWide();
                if (const auto* v = msg.find("sourceName")) cfg.sourceName = v->asWide();
                if (const auto* v = msg.find("sourceEndpointId")) cfg.sourceEndpointId = v->asWide();
                if (const auto* v = msg.find("destEndpointId")) cfg.destEndpointId = v->asWide();
                if (const auto* v = msg.find("destName")) cfg.destName = v->asWide();
                if (const auto* v = msg.find("srcChL")) cfg.srcChL = v->asUint(0);
                if (const auto* v = msg.find("srcChR")) cfg.srcChR = v->asUint(1);
                if (const auto* v = msg.find("inputMode")) {
                    const auto m = v->asString();
                    if (m == "mono_l") cfg.inputMode = InputChannelMode::MonoLeft;
                    else if (m == "mono_r") cfg.inputMode = InputChannelMode::MonoRight;
                    else cfg.inputMode = InputChannelMode::StereoPair;
                }
                if (const auto* v = msg.find("destChL")) cfg.destChL = v->asUint(0);
                if (const auto* v = msg.find("destChR")) cfg.destChR = v->asUint(1);
                if (cfg.destEndpointId.empty()) return;
                engine->addRoute(std::move(cfg));
                pushState(true);
                return;
            }
            if (cmd == "removeRoute") {
                if (const auto* id = msg.find("id")) engine->removeRoute(id->asString());
                pushState(true);
                return;
            }
            if (cmd == "updateRoute") {
                const auto* id = msg.find("id");
                const auto* patch = msg.find("patch");
                if (id && patch && patch->isObject()) engine->updateRoute(id->asString(), *patch);
                pushState(true);
                return;
            }
            if (cmd == "clearAllRoutes") {
                engine->clearAllRoutes();
                pushState(true);
                return;
            }
            if (cmd == "undo") {
                engine->undo();
                pushState(true);
                return;
            }
            if (cmd == "setPanicMute") {
                if (const auto* m = msg.find("muted")) engine->setPanicMute(m->asBool());
                pushState(true);
                return;
            }
            if (cmd == "clearClips") {
                engine->clearClips();
                pushState(true);
                return;
            }
            if (cmd == "setRestoreOnLaunch") {
                if (const auto* v = msg.find("enabled")) engine->setRestoreOnLaunch(v->asBool(true));
                pushState(true);
                return;
            }
            if (cmd == "unmuteAppInWindows") {
                if (const auto* rid = msg.find("routeId")) engine->unmuteAppInWindows(rid->asString());
                pushState(true);
                return;
            }
            if (cmd == "openAppVolumeSettings") {
                ShellExecuteW(hwnd, L"open", L"ms-settings:apps-volume", nullptr, nullptr, SW_SHOWNORMAL);
                return;
            }
            if (cmd == "saveSnapshot") {
                const int slot = msg.find("slot") ? msg.find("slot")->asInt(0) : 0;
                const std::string name = msg.find("name") ? msg.find("name")->asString() : "";
                engine->saveSnapshot(slot, name);
                pushState(true);
                return;
            }
            if (cmd == "recallSnapshot") {
                const int slot = msg.find("slot") ? msg.find("slot")->asInt(0) : 0;
                engine->recallSnapshot(slot);
                pushState(true);
                return;
            }
            if (cmd == "clearSnapshot") {
                const int slot = msg.find("slot") ? msg.find("slot")->asInt(0) : 0;
                engine->clearSnapshot(slot);
                pushState(true);
                return;
            }
            if (cmd == "quitApp") {
                quitting = true;
                DestroyWindow(hwnd);
                return;
            }
        } catch (...) {
        }
    }

    void attachController(ICoreWebView2Controller* ctrl) {
        controller = ctrl;
        controller->get_CoreWebView2(&webview);
        uiReady = false;
        lastStateJson.clear();

        // Warm Carbon (#171615) background to eliminate white flash
        ComPtr<ICoreWebView2Controller2> ctrl2;
        if (SUCCEEDED(controller.As(&ctrl2))) {
            COREWEBVIEW2_COLOR bg{0xFF, 0x17, 0x16, 0x15};
            ctrl2->put_DefaultBackgroundColor(bg);
        }
        // Block external file drops so dragging files from Explorer never navigates the WebView
        ComPtr<ICoreWebView2Controller4> ctrl4;
        if (SUCCEEDED(controller.As(&ctrl4))) {
            ctrl4->put_AllowExternalDrop(FALSE);
        }

        ComPtr<ICoreWebView2Settings> settings;
        if (webview && SUCCEEDED(webview->get_Settings(&settings))) {
            settings->put_AreDefaultContextMenusEnabled(FALSE);
            settings->put_IsStatusBarEnabled(FALSE);
            settings->put_IsZoomControlEnabled(FALSE);
            settings->put_AreHostObjectsAllowed(FALSE);
#ifdef NDEBUG
            settings->put_AreDevToolsEnabled(FALSE);
#else
            settings->put_AreDevToolsEnabled(TRUE);
#endif
            ComPtr<ICoreWebView2Settings3> settings3;
            if (SUCCEEDED(settings.As(&settings3))) {
                settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
            }
        }

        if (webview) {
            EventRegistrationToken token{};
            // Strict navigation allow-list (top-level & frames)
            webview->add_NavigationStarting(
                Callback<ICoreWebView2NavigationStartingEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                        LPWSTR raw = nullptr;
                        if (SUCCEEDED(args->get_Uri(&raw)) && raw) {
                            std::unique_ptr<wchar_t, TaskMemoryDeleter> uri(raw);
                            if (!isTrustedOrigin(uri.get())) args->put_Cancel(TRUE);
                        } else {
                            args->put_Cancel(TRUE);
                        }
                        return S_OK;
                    })
                    .Get(),
                &token);

            webview->add_FrameNavigationStarting(
                Callback<ICoreWebView2NavigationStartingEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                        LPWSTR raw = nullptr;
                        if (SUCCEEDED(args->get_Uri(&raw)) && raw) {
                            std::unique_ptr<wchar_t, TaskMemoryDeleter> uri(raw);
                            if (!isTrustedOrigin(uri.get())) args->put_Cancel(TRUE);
                        } else {
                            args->put_Cancel(TRUE);
                        }
                        return S_OK;
                    })
                    .Get(),
                &token);

            // Deny popup windows
            webview->add_NewWindowRequested(
                Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                        args->put_Handled(TRUE);
                        return S_OK;
                    })
                    .Get(),
                &token);

            // Renderer crash recovery without disturbing live audio!
            webview->add_ProcessFailed(
                Callback<ICoreWebView2ProcessFailedEventHandler>(
                    [this](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
                        COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
                        if (SUCCEEDED(args->get_ProcessFailedKind(&kind)) &&
                            kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
                            controller.Reset();
                            webview.Reset();
                            uiReady = false;
                            initWebView();
                        } else if (webview) {
                            webview->Reload();
                        }
                        return S_OK;
                    })
                    .Get(),
                &token);

            // Origin-verified WebMessage handler
            webview->add_WebMessageReceived(
                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                    [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                        LPWSTR srcRaw = nullptr;
                        if (FAILED(args->get_Source(&srcRaw)) || !srcRaw) return S_OK;
                        std::unique_ptr<wchar_t, TaskMemoryDeleter> srcGuard(srcRaw);
                        if (!isTrustedOrigin(srcGuard.get())) return S_OK;

                        LPWSTR raw = nullptr;
                        if (SUCCEEDED(args->TryGetWebMessageAsString(&raw)) && raw) {
                            std::unique_ptr<wchar_t, TaskMemoryDeleter> guard(raw);
                            handleWebMessage(guard.get());
                        }
                        return S_OK;
                    })
                    .Get(),
                &token);

            ComPtr<ICoreWebView2_3> webview3;
            const std::wstring uiFolder = locateUiFolder();
            if (SUCCEEDED(webview.As(&webview3))) {
                webview3->SetVirtualHostNameToFolderMapping(
                    L"patchribbon.local",
                    uiFolder.c_str(),
                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
                webview->Navigate(L"https://patchribbon.local/index.html");
            } else {
                MessageBoxW(hwnd, L"WebView2 runtime version is too old (missing virtual host mapping).",
                    L"Patch Ribbon", MB_ICONERROR);
            }
        }

        resizeWebView();
        const bool visibleNow = IsWindowVisible(hwnd) && !IsIconic(hwnd);
        controller->put_IsVisible(visibleNow ? TRUE : FALSE);
        if (visibleNow) startMeterTimer();
        SetTimer(hwnd, kStateTimer, 400, nullptr);
    }

    void initWebView() {
        const std::wstring userData = webViewUserDataDir();
        const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, userData.c_str(), nullptr,
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [this](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                    if (FAILED(result) || !env) {
                        MessageBoxW(hwnd,
                            L"Microsoft Edge WebView2 Runtime could not be initialized.",
                            L"Patch Ribbon", MB_ICONERROR);
                        return result;
                    }
                    webViewEnv = env;
                    env->CreateCoreWebView2Controller(
                        hwnd,
                        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [this](HRESULT ctrlResult, ICoreWebView2Controller* ctrl) -> HRESULT {
                                if (FAILED(ctrlResult) || !ctrl) {
                                    MessageBoxW(hwnd, L"Failed to create WebView2 controller.",
                                        L"Patch Ribbon", MB_ICONERROR);
                                    return ctrlResult;
                                }
                                attachController(ctrl);
                                return S_OK;
                            })
                            .Get());
                    return S_OK;
                })
                .Get());
        if (FAILED(hr)) {
            MessageBoxW(hwnd, L"Failed to start WebView2 host.", L"Patch Ribbon", MB_ICONERROR);
        }
    }

    LRESULT handle(UINT msg, WPARAM wParam, LPARAM lParam) {
        if (gMsgTaskbarCreated && msg == gMsgTaskbarCreated) {
            trayAdded = false;
            addTrayIcon();
            pushState(true);
            return 0;
        }
        if (gMsgShowExisting && msg == gMsgShowExisting) {
            setForegroundVisible(true);
            return 0;
        }

        switch (msg) {
        case WM_CREATE:
            applyDarkTitlebar();
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(iconNormal));
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(iconNormal));
            addTrayIcon();
            hotkeyRegistered = (RegisterHotKey(hwnd, kGlobalSafeMuteHotkeyId,
                MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'M') != FALSE);
            initWebView();
            return 0;
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) {
                stopMeterTimer();
                if (controller) controller->put_IsVisible(FALSE);
            } else {
                if (controller) controller->put_IsVisible(TRUE);
                startMeterTimer();
                resizeWebView();
            }
            return 0;
        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                    suggested->right - suggested->left, suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            resizeWebView();
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            const UINT dpi = GetDpiForWindow(hwnd);
            info->ptMinTrackSize = {MulDiv(960, dpi, 96), MulDiv(600, dpi, 96)};
            return 0;
        }
        case WM_HOTKEY:
            if (wParam == kGlobalSafeMuteHotkeyId) {
                engine->setPanicMute(!engine->isPanicMuted());
                pushState(true);
            }
            return 0;
        case WM_TIMER:
            if (wParam == kMeterTimer) pushMeters();
            else if (wParam == kStateTimer) pushState(false);
            return 0;
        case WM_TRAYICON:
            if (LOWORD(lParam) == WM_LBUTTONDBLCLK || LOWORD(lParam) == WM_LBUTTONUP) {
                setForegroundVisible(true);
            } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
                showTrayMenu();
            }
            return 0;
        case WM_ENDSESSION:
            if (wParam == TRUE && engine) {
                engine->flushStateNow();
            }
            return 0;
        case WM_CLOSE:
            if (!quitting && trayAdded) {
                setForegroundVisible(false);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            stopMeterTimer();
            KillTimer(hwnd, kStateTimer);
            if (hotkeyRegistered) UnregisterHotKey(hwnd, kGlobalSafeMuteHotkeyId);
            removeTrayIcon();
            if (controller) {
                controller->Close();
                controller.Reset();
            }
            webview.Reset();
            webViewEnv.Reset();
            engine.reset();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    gMsgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    gMsgShowExisting = RegisterWindowMessageW(L"PatchRibbonShowWindow");

    // Single-instance guard: focus existing Patch Ribbon window instead of doubling audio!
    Handle singleMutex(CreateMutexW(nullptr, TRUE, L"Local\\PatchRibbonSingleInstance"));
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        for (int attempt = 0; attempt < 10; ++attempt) {
            HWND existing = FindWindowW(L"PatchRibbonVfdHost", nullptr);
            if (existing) {
                PostMessageW(existing, gMsgShowExisting, 0, 0);
                break;
            }
            Sleep(100);
        }
        return 0;
    }

    const Apartment sta(COINIT_APARTMENTTHREADED);

    HostWindow host;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance;
    wc.lpszClassName = L"PatchRibbonVfdHost";
    wc.lpfnWndProc = HostWindow::dispatch;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = host.iconNormal;
    wc.hIconSm = host.iconNormal;
    HBRUSH carbonBrush = CreateSolidBrush(RGB(0x17, 0x16, 0x15));
    wc.hbrBackground = carbonBrush;
    if (!RegisterClassExW(&wc)) {
        DeleteObject(carbonBrush);
        return 1;
    }

    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    const UINT dpi = GetDpiForSystem();
    RECT bounds{0, 0, MulDiv(1240, dpi, 96), MulDiv(780, dpi, 96)};
    AdjustWindowRectExForDpi(&bounds, style, FALSE, 0, dpi);

    const HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Patch Ribbon", style,
        CW_USEDEFAULT, CW_USEDEFAULT,
        bounds.right - bounds.left, bounds.bottom - bounds.top,
        nullptr, nullptr, instance, &host);
    if (!hwnd) {
        DeleteObject(carbonBrush);
        return 1;
    }

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg{};
    int result;
    while ((result = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    DeleteObject(carbonBrush);
    return result < 0 ? 1 : static_cast<int>(msg.wParam);
}
