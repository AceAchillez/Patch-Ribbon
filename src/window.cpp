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

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

// Synthesize a crisp 32x32 VFD Hardware icon (Warm Carbon + Pantone 2027 Aqua Splash nodes)
HICON createBrandIcon() {
    constexpr int W = 32, H = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = W;
    bi.bV5Height = -H; // top-down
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

    // Rounded Warm Carbon tile with Aqua Splash border & signal nodes
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const float dx = std::max(0.0f, std::abs(x - 15.5f) - 10.5f);
            const float dy = std::max(0.0f, std::abs(y - 15.5f) - 10.5f);
            const float d = std::hypot(dx, dy);
            if (d <= 4.5f) {
                if (d >= 3.2f) setPx(x, y, 0xFF85CED1); // Aqua Splash border
                else setPx(x, y, 0xFF171615);           // Warm Carbon fill
            } else {
                setPx(x, y, 0x00000000);
            }
        }
    }

    auto drawDot = [&](float cx, float cy, float r, std::uint32_t argb) {
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                if (std::hypot(x - cx, y - cy) <= r) setPx(x, y, argb);
            }
        }
    };

    // Draw twin woven Patch Ribbon signal waves across Warm Carbon tile
    auto drawRibbon = [&](float yStart, float yEnd, float amp, std::uint32_t argb) {
        for (int i = 0; i <= 60; ++i) {
            const float t = i / 60.0f;
            const float x = 7.0f + 18.0f * t;
            const float y = yStart + (yEnd - yStart) * t + amp * std::sin(t * 3.1415926f);
            drawDot(x, y, 1.55f, argb);
        }
    };
    drawRibbon(21.0f, 11.0f, 3.2f, 0xFFA8A399);
    drawRibbon(11.0f, 21.0f, -3.2f, 0xFF85CED1);
    drawDot(7.5f, 11.0f, 2.6f, 0xFF85CED1);
    drawDot(7.5f, 21.0f, 2.6f, 0xFFA8A399);
    drawDot(24.5f, 11.0f, 2.6f, 0xFFA8A399);
    drawDot(24.5f, 21.0f, 2.6f, 0xFF85CED1);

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

std::wstring locateUiFolder() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();

    const std::filesystem::path candidates[] = {
        exeDir / L"ui",
        exeDir.parent_path().parent_path() / L"ui" / L"dist",
        std::filesystem::current_path() / L"ui" / L"dist"
    };
    for (const auto& c : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(c / L"index.html", ec)) {
            return std::filesystem::weakly_canonical(c, ec).wstring();
        }
    }
    return (exeDir / L"ui").wstring();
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

class HostWindow {
public:
    HostWindow() : icon(createBrandIcon()), engine(std::make_unique<RoutingEngine>()) {}
    ~HostWindow() {
        removeTrayIcon();
        if (icon) DestroyIcon(icon);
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
    HICON icon{};

private:
    std::unique_ptr<RoutingEngine> engine;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    bool uiReady = false;
    bool trayAdded = false;
    bool quitting = false;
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
        if (trayAdded) return;
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = kTrayId;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = icon;
        wcscpy_s(nid.szTip, L"Patch Ribbon — Live Audio Router");
        if (Shell_NotifyIconW(NIM_ADD, &nid)) trayAdded = true;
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

    void showTrayMenu() {
        HMENU menu = CreatePopupMenu();
        if (!menu) return;
        AppendMenuW(menu, MF_STRING, kMenuOpen, L"Open Patch Ribbon");
        AppendMenuW(menu, MF_STRING | (engine->isPanicMuted() ? MF_CHECKED : 0),
            kMenuSafeMute, L"Safe Mute (All Outputs)");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit Patch Ribbon");

        POINT pt{};
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        const UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (cmd == kMenuOpen) {
            ShowWindow(hwnd, SW_SHOW);
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            pushState(true);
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

    void postJson(const std::string& utf8) const {
        if (!webview || !uiReady) return;
        const std::wstring wide = toWide(utf8);
        webview->PostWebMessageAsJson(wide.c_str());
    }

    void pushState(bool force = false) {
        if (!webview || !uiReady) return;
        Json envelope = Json::object();
        envelope["type"] = "state";
        envelope["data"] = engine->getFullStateJson();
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
                pushState(true);
                return;
            }
            if (cmd == "addRoute") {
                RouteConfig cfg;
                if (const auto* k = msg.find("sourceKind")) {
                    cfg.sourceKind = (k->asString() == "capture") ? SourceKind::CaptureDevice : SourceKind::App;
                }
                if (const auto* v = msg.find("sourcePid")) cfg.sourcePid = static_cast<DWORD>(v->asUint());
                if (const auto* v = msg.find("sourceExe")) cfg.sourceExe = v->asWide();
                if (const auto* v = msg.find("sourceName")) cfg.sourceName = v->asWide();
                if (const auto* v = msg.find("sourceEndpointId")) cfg.sourceEndpointId = v->asWide();
                if (const auto* v = msg.find("destEndpointId")) cfg.destEndpointId = v->asWide();
                if (const auto* v = msg.find("destName")) cfg.destName = v->asWide();
                if (const auto* v = msg.find("destChL")) cfg.destChL = v->asUint(0);
                if (const auto* v = msg.find("destChR")) cfg.destChR = v->asUint(1);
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
            if (cmd == "setOriginalAppMute") {
                const auto* rid = msg.find("routeId");
                const auto* m = msg.find("mute");
                if (rid && m) engine->setOriginalAppMute(rid->asString(), m->asBool());
                pushState(true);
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
        } catch (...) {
        }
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
                    env->CreateCoreWebView2Controller(
                        hwnd,
                        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [this](HRESULT ctrlResult, ICoreWebView2Controller* ctrl) -> HRESULT {
                                if (FAILED(ctrlResult) || !ctrl) return ctrlResult;
                                controller = ctrl;
                                controller->get_CoreWebView2(&webview);

                                // Match Warm Carbon (#171615) background to eliminate white flash
                                ComPtr<ICoreWebView2Controller2> ctrl2;
                                if (SUCCEEDED(controller.As(&ctrl2))) {
                                    COREWEBVIEW2_COLOR bg{0xFF, 0x17, 0x16, 0x15};
                                    ctrl2->put_DefaultBackgroundColor(bg);
                                }

                                ComPtr<ICoreWebView2Settings> settings;
                                if (webview && SUCCEEDED(webview->get_Settings(&settings))) {
                                    settings->put_AreDefaultContextMenusEnabled(FALSE);
                                    settings->put_IsStatusBarEnabled(FALSE);
                                    settings->put_IsZoomControlEnabled(FALSE);
                                    settings->put_AreDevToolsEnabled(TRUE);
                                }

                                if (webview) {
                                    EventRegistrationToken token{};
                                    webview->add_WebMessageReceived(
                                        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                            [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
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
                                            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                        webview->Navigate(L"https://patchribbon.local/index.html");
                                    } else {
                                        const std::wstring fileUrl = L"file:///" + uiFolder + L"\\index.html";
                                        webview->Navigate(fileUrl.c_str());
                                    }
                                }

                                resizeWebView();
                                controller->put_IsVisible(TRUE);
                                SetTimer(hwnd, kMeterTimer, 16, nullptr);  // ~60 FPS meters
                                SetTimer(hwnd, kStateTimer, 400, nullptr); // live topology sync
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
        switch (msg) {
        case WM_CREATE:
            applyDarkTitlebar();
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon));
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon));
            addTrayIcon();
            initWebView();
            return 0;
        case WM_SIZE:
            resizeWebView();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            const UINT dpi = GetDpiForWindow(hwnd);
            info->ptMinTrackSize = {MulDiv(960, dpi, 96), MulDiv(600, dpi, 96)};
            return 0;
        }
        case WM_TIMER:
            if (wParam == kMeterTimer) pushMeters();
            else if (wParam == kStateTimer) pushState(false);
            return 0;
        case WM_TRAYICON:
            if (LOWORD(lParam) == WM_LBUTTONDBLCLK || LOWORD(lParam) == WM_LBUTTONUP) {
                ShowWindow(hwnd, SW_SHOW);
                if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
                pushState(true);
            } else if (LOWORD(lParam) == WM_RBUTTONUP || LOWORD(lParam) == WM_CONTEXTMENU) {
                showTrayMenu();
            }
            return 0;
        case WM_CLOSE:
            if (!quitting && trayAdded) {
                // Keep live audio routing active in the system tray!
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd, kMeterTimer);
            KillTimer(hwnd, kStateTimer);
            removeTrayIcon();
            if (controller) {
                controller->Close();
                controller.Reset();
            }
            webview.Reset();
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
    const Apartment sta(COINIT_APARTMENTTHREADED);

    HostWindow host;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance;
    wc.lpszClassName = L"PatchRibbonVfdHost";
    wc.lpfnWndProc = HostWindow::dispatch;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = host.icon;
    wc.hIconSm = host.icon;
    HBRUSH carbonBrush = CreateSolidBrush(RGB(0x17, 0x16, 0x15));
    wc.hbrBackground = carbonBrush;
    if (!RegisterClassExW(&wc)) {
        DeleteObject(carbonBrush);
        return 1;
    }

    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    const UINT dpi = GetDpiForSystem();
    RECT bounds{0, 0, MulDiv(1220, dpi, 96), MulDiv(760, dpi, 96)};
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
