#include "route.hpp"

#include <commctrl.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <tuple>

#ifdef _MSC_VER
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace {
using namespace free_route;
enum ControlId { sourceId = 101, outputId, refreshId, startId, stopId };
constexpr int minimumWidth = 630;
constexpr int minimumHeight = 480;
constexpr UINT_PTR refreshTimer = 1;

void writeText(HWND control, const std::wstring& text) {
    if (GetWindowTextLengthW(control) == static_cast<int>(text.size())) {
        std::wstring current(text.size() + 1, L'\0');
        GetWindowTextW(control, current.data(), static_cast<int>(current.size()));
        current.resize(text.size());
        if (current == text) return;
    }
    SetWindowTextW(control, text.c_str());
}

struct Meter {
    HWND label{};
    HWND bar{};
    HWND reading{};

    void show(float peak) const {
        const auto db = peak > 0 ? 20 * std::log10(peak) : -60.f;
        const auto position = static_cast<int>(std::lround((std::clamp(db, -60.f, 0.f) + 60.f) * 100 / 60));
        SendMessageW(bar, PBM_SETPOS, position, 0);
        writeText(reading, db <= -60.f ? L"Silent" : std::to_wstring(static_cast<int>(std::lround(db))) + L" dBFS");
    }
};

class Window {
public:
    explicit Window(HINSTANCE instance) : instance(instance) {}
    ~Window() {
        if (bodyFont) DeleteObject(bodyFont);
        if (titleFont) DeleteObject(titleFont);
    }

    static LRESULT CALLBACK dispatch(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            auto* self = static_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        return self ? self->handle(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
    }

    HWND hwnd{};

private:
    HINSTANCE instance;
    ComPtr<IMMDeviceEnumerator> enumerator;
    std::vector<Session> sessions;
    std::vector<Endpoint> endpoints;
    std::unique_ptr<RoutingSession> route;
    bool stopping = false;
    HFONT bodyFont{};
    HFONT titleFont{};
    std::vector<HWND> controls;
    HWND title{}, description{}, sourceLabel{}, source{}, outputLabel{}, output{}, refresh{}, start{}, stop{};
    HWND levels{}, status{}, note{}, counters{};
    std::array<Meter, 4> meters{};

    HWND control(const wchar_t* type, const wchar_t* text, DWORD style, int id = 0) {
        auto child = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        if (!child) check(HRESULT_FROM_WIN32(GetLastError()), L"Create desktop control");
        controls.push_back(child);
        return child;
    }

    HWND label(const wchar_t* text, DWORD style = SS_LEFT) { return control(L"Static", text, style); }

    int scale(int size) const { return MulDiv(size, GetDpiForWindow(hwnd), 96); }

    void setFonts() {
        const auto updatedBody = CreateFontW(-scale(16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        const auto updatedTitle = CreateFontW(-scale(32), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        for (const auto child : controls) {
            const auto font = child == title ? updatedTitle : updatedBody;
            SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
        if (bodyFont) DeleteObject(bodyFont);
        if (titleFont) DeleteObject(titleFont);
        bodyFont = updatedBody;
        titleFont = updatedTitle;
    }

    void layout() const {
        if (!title) return;
        RECT client{};
        GetClientRect(hwnd, &client);
        const int width = MulDiv(client.right, 96, GetDpiForWindow(hwnd));
        constexpr int edge = 28;
        const int content = width - 2 * edge;
        const auto place = [&](HWND child, int x, int y, int w, int h) {
            MoveWindow(child, scale(x), scale(y), scale(w), scale(h), TRUE);
        };
        place(title, edge, 24, content, 44);
        place(description, edge, 71, content, 24);
        place(sourceLabel, edge, 112, content, 21);
        place(source, edge, 136, content, 265);
        place(outputLabel, edge, 178, content, 21);
        place(output, edge, 202, content, 265);
        place(refresh, edge, 247, 120, 34);
        place(start, width - edge - 230, 247, 122, 34);
        place(stop, width - edge - 100, 247, 100, 34);
        place(levels, edge, 303, content, 22);
        const auto meterWidth = (content - 28) / 2;
        for (std::size_t index = 0; index < meters.size(); ++index) {
            const auto& meter = meters[index];
            const int x = edge + static_cast<int>(index / 2) * (meterWidth + 28);
            const int y = 332 + static_cast<int>(index % 2) * 28;
            place(meter.label, x, y - 3, 63, 23);
            place(meter.bar, x + 65, y, meterWidth - 133, 15);
            place(meter.reading, x + meterWidth - 64, y - 3, 64, 23);
        }
        place(status, edge, 407, content, 42);
        place(note, edge, 452, content, 26);
        place(counters, edge, 484, content, 23);
    }

    void initialize() {
        enumerator = makeEnumerator();
        title = label(L"Free Route");
        description = label(L"Route an app’s stereo audio to a playback device.");
        sourceLabel = label(L"&Source app");
        source = control(WC_COMBOBOXW, L"Source app", CBS_DROPDOWNLIST | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, sourceId);
        outputLabel = label(L"&Playback output");
        output = control(WC_COMBOBOXW, L"Playback output", CBS_DROPDOWNLIST | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP, outputId);
        refresh = control(L"Button", L"&Refresh list", BS_PUSHBUTTON | WS_TABSTOP, refreshId);
        start = control(L"Button", L"S&tart route", BS_DEFPUSHBUTTON | WS_TABSTOP, startId);
        stop = control(L"Button", L"St&op route", BS_PUSHBUTTON | WS_TABSTOP, stopId);
        levels = label(L"Signal levels");
        constexpr const wchar_t* names[] = {L"Input L", L"Input R", L"Output L", L"Output R"};
        for (std::size_t index = 0; index < meters.size(); ++index) {
            auto& meter = meters[index];
            meter.label = label(names[index]);
            meter.bar = control(PROGRESS_CLASSW, names[index], PBS_SMOOTH);
            SendMessageW(meter.bar, PBM_SETRANGE32, 0, 100);
            meter.reading = label(L"Silent", SS_RIGHT);
        }
        status = label(L"Ready. Choose an app and an output.");
        note = label(L"");
        counters = label(L"");
        setFonts();
        layout();
        refreshChoices();
        SetTimer(hwnd, refreshTimer, 125, nullptr);
    }

    template <typename T>
    static const T* selection(HWND combo, const std::vector<T>& items) {
        const auto index = static_cast<std::size_t>(SendMessageW(combo, CB_GETCURSEL, 0, 0));
        return index < items.size() ? &items[index] : nullptr;
    }

    void refreshChoices() {
        const auto* currentSource = selection(source, sessions);
        const auto currentPid = currentSource ? currentSource->pid : 0;
        const auto* currentOutput = selection(output, endpoints);
        const auto currentId = currentOutput ? currentOutput->id : L"";
        auto nextSessions = listSessions(enumerator.Get());
        auto nextEndpoints = listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE);
        std::sort(nextSessions.begin(), nextSessions.end(), [](const Session& a, const Session& b) {
            if (a.active != b.active) return a.active;
            return std::tie(a.app, a.pid, a.endpoint) < std::tie(b.app, b.pid, b.endpoint);
        });
        std::sort(nextEndpoints.begin(), nextEndpoints.end(), [](const Endpoint& a, const Endpoint& b) {
            return std::tie(a.name, a.id) < std::tie(b.name, b.id);
        });
        SendMessageW(source, CB_RESETCONTENT, 0, 0);
        SendMessageW(output, CB_RESETCONTENT, 0, 0);
        sessions.clear();
        int sourceIndex = -1;
        for (auto& item : nextSessions) {
            if (std::any_of(sessions.begin(), sessions.end(), [&](const auto& shown) { return shown.pid == item.pid; })) continue;
            const auto text = item.app + L"  ·  " + std::to_wstring(item.pid) + (item.active ? L"  ·  Playing" : L"  ·  Idle");
            if (SendMessageW(source, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str())) < 0) break;
            if (item.pid == currentPid) sourceIndex = static_cast<int>(sessions.size());
            sessions.push_back(std::move(item));
        }
        endpoints.clear();
        int outputIndex = -1;
        for (auto& endpoint : nextEndpoints) {
            if (SendMessageW(output, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(endpoint.name.c_str())) < 0) break;
            if (currentId == endpoint.id) outputIndex = static_cast<int>(endpoints.size());
            endpoints.push_back(std::move(endpoint));
        }
        SendMessageW(source, CB_SETCURSEL, sourceIndex, 0);
        SendMessageW(output, CB_SETCURSEL, outputIndex, 0);
        updateControls();
        writeText(status, sessions.empty() ? L"Start playback in an app, then refresh the list." :
            endpoints.empty() ? L"No Windows playback outputs are available." : L"Choose an app and an output.");
    }

    void updateControls() const {
        const auto* app = selection(source, sessions);
        const auto* endpoint = selection(output, endpoints);
        const bool idle = !route;
        EnableWindow(source, idle);
        EnableWindow(output, idle);
        EnableWindow(refresh, idle);
        EnableWindow(start, idle && app && endpoint);
        EnableWindow(stop, !idle && !stopping);
        writeText(note, app && endpoint && app->endpointId == endpoint->id ?
            L"This output also plays the original audio. You may hear it twice." : L"The app keeps playing on its original output.");
    }

    void startRoute() {
        if (route) return;
        const auto* app = selection(source, sessions);
        const auto* endpoint = selection(output, endpoints);
        if (!app || !endpoint) return;
        route = std::make_unique<RoutingSession>(app->pid, *endpoint);
        writeText(status, L"Opening " + app->app + L" → " + endpoint->name + L"…");
        writeText(counters, L"");
        updateControls();
        SetFocus(stop);
    }

    void stopRoute() {
        if (!route || stopping) return;
        stopping = true;
        route->requestStop();
        writeText(status, L"Stopping route…");
        updateControls();
    }

    void pollRoute() {
        if (!route) return;
        const auto finished = route->isFinished();
        const auto updates = route->status.takeUpdates();
        if (!stopping && !updates.empty()) writeText(status, updates.back());
        const auto in = route->status.input.take();
        const auto out = route->status.output.take();
        const std::array values{in.left, in.right, out.left, out.right};
        for (std::size_t i = 0; i < meters.size(); ++i) meters[i].show(finished ? 0.f : values[i]);
        writeText(counters, L"Buffer underruns  " + std::to_wstring(route->status.underruns.load()) +
            L"    Overruns  " + std::to_wstring(route->status.overruns.load()) +
            L"    Capture interruptions  " + std::to_wstring(route->status.discontinuities.load()));
        if (finished) {
            if (route->sourceExited()) {
                const auto index = SendMessageW(source, CB_GETCURSEL, 0, 0);
                if (index >= 0 && static_cast<std::size_t>(index) < sessions.size()) {
                    SendMessageW(source, CB_DELETESTRING, index, 0);
                    sessions.erase(sessions.begin() + index);
                    SendMessageW(source, CB_SETCURSEL, static_cast<WPARAM>(-1), 0);
                }
                writeText(status, L"Source app exited. Restart it, refresh the list, and select it again.");
            } else if (stopping) {
                writeText(status, L"Route stopped.");
            }
            route.reset();
            stopping = false;
            updateControls();
            const auto focus = GetFocus();
            if (!focus || focus == stop) SetFocus(IsWindowEnabled(start) ? start : refresh);
        }
    }

    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) {
        try {
            switch (message) {
            case WM_CREATE: initialize(); return 0;
            case WM_SIZE: layout(); return 0;
            case WM_DPICHANGED: {
                const auto& rect = *reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
                setFonts();
                layout();
                return 0;
            }
            case WM_GETMINMAXINFO: {
                auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
                info->ptMinTrackSize = {scale(minimumWidth), scale(minimumHeight + 82)};
                return 0;
            }
            case WM_COMMAND:
                if (HIWORD(wParam) == CBN_SELCHANGE) updateControls();
                if (HIWORD(wParam) == BN_CLICKED) {
                    switch (LOWORD(wParam)) {
                    case refreshId: if (!route) refreshChoices(); break;
                    case startId: startRoute(); break;
                    case stopId: stopRoute(); break;
                    }
                }
                return 0;
            case WM_TIMER: if (wParam == refreshTimer) pollRoute(); return 0;
            case WM_DESTROY:
                KillTimer(hwnd, refreshTimer);
                route.reset();
                PostQuitMessage(0);
                return 0;
            }
        } catch (const AudioError& error) {
            const auto messageText = describe(error);
            if (message == WM_CREATE) {
                MessageBoxW(hwnd, messageText.c_str(), L"Free Route", MB_ICONERROR);
                return -1;
            }
            writeText(status, messageText);
            return 0;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
};
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const INITCOMMONCONTROLSEX controls{sizeof(INITCOMMONCONTROLSEX), ICC_PROGRESS_CLASS};
    if (!InitCommonControlsEx(&controls)) return 1;
    try {
        const Apartment apartment;
        Window window(instance);
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.hInstance = instance;
        windowClass.lpszClassName = L"FreeRouteDesktop";
        windowClass.lpfnWndProc = Window::dispatch;
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        if (!RegisterClassExW(&windowClass)) return 1;
        constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        const auto dpi = GetDpiForSystem();
        RECT bounds{0, 0, MulDiv(760, dpi, 96), MulDiv(528, dpi, 96)};
        AdjustWindowRectExForDpi(&bounds, style, FALSE, 0, dpi);
        const auto hwnd = CreateWindowExW(0, windowClass.lpszClassName, L"Free Route", style,
            CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, instance, &window);
        if (!hwnd) return 1;
        ShowWindow(hwnd, show);
        MSG msg{};
        int result;
        while ((result = GetMessageW(&msg, nullptr, 0, 0)) > 0) {
            if (!IsDialogMessageW(hwnd, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        return result < 0 ? 1 : static_cast<int>(msg.wParam);
    } catch (const AudioError& error) {
        MessageBoxW(nullptr, describe(error).c_str(), L"Free Route", MB_ICONERROR);
        return 1;
    }
}
