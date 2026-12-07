#include "engine.hpp"
#include "route.hpp"

#include <fcntl.h>
#include <iomanip>
#include <io.h>
#include <iostream>

namespace {
using namespace patch_ribbon;

HANDLE consoleStop = nullptr;
BOOL WINAPI onConsoleControl(DWORD signal) {
    if (signal != CTRL_C_EVENT && signal != CTRL_BREAK_EVENT) return FALSE;
    SetEvent(consoleStop);
    return TRUE;
}

void publish(RouteStatus& status, bool final = false) {
    for (const auto& message : status.takeUpdates()) std::wcout << message << L'\n';
    if (!final) {
        const auto input = status.input.take();
        const auto output = status.output.take();
        std::wcout << std::fixed << std::setprecision(3)
            << L"Input L " << input.left << L" R " << input.right
            << L" | Output L " << output.left << L" R " << output.right << L'\n';
    }
    std::wcout << L"Underruns " << status.underruns.load() << L" | Overruns " << status.overruns.load()
        << L" | Capture discontinuities " << status.discontinuities.load() << std::endl;
}

void usage() {
    std::wcout << L"Patch Ribbon | Windows audio routing\n"
        << L"  patch-ribbon outputs\n"
        << L"  patch-ribbon apps\n"
        << L"  patch-ribbon route <app PID> \"<output ID>\" [seconds]\n"
        << L"  patch-ribbon engine <app PID> \"<output ID>\" [seconds]\n"
        << L"Press Ctrl+C to stop. The original app playback stays active.\n";
}

int route(DWORD pid, const Endpoint& output, DWORD seconds) {
    RoutingSession session(pid, output);
    consoleStop = session.stopEvent();
    if (!SetConsoleCtrlHandler(onConsoleControl, TRUE)) {
        check(HRESULT_FROM_WIN32(GetLastError()), L"Set up Ctrl+C");
    }
    std::wcout << L"Source: " << session.app() << L" (PID " << pid << L")\n"
        << L"Output: " << output.name << L" [" << output.id << L"]" << std::endl;
    const auto deadline = seconds ? GetTickCount64() + 1000ULL * seconds : 0;
    while (WaitForSingleObject(session.finishedEvent(), 1000) == WAIT_TIMEOUT) {
        publish(session.status);
        if (deadline && GetTickCount64() >= deadline) session.requestStop();
    }
    SetConsoleCtrlHandler(onConsoleControl, FALSE);
    publish(session.status, true);
    std::wcout << L"Route stopped." << std::endl;
    return session.status.failed ? 1 : 0;
}
}

int wmain(int argc, wchar_t* argv[]) {
    _setmode(_fileno(stdout), _O_U8TEXT);
    _setmode(_fileno(stderr), _O_U8TEXT);
    try {
        if (argc < 2) { usage(); return 2; }
        const std::wstring_view command(argv[1]);
        if (command == L"--help") { usage(); return 0; }
        const Apartment apartment;
        const auto enumerator = makeEnumerator();
        if (command == L"outputs" && argc == 2) {
            for (const auto& endpoint : listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE)) {
                std::wcout << endpoint.id << L"\t" << endpoint.name << L'\n';
            }
            return 0;
        }
        if (command == L"apps" && argc == 2) {
            for (const auto& session : listSessions(enumerator.Get())) {
                std::wcout << session.pid << L"\t" << session.app << L"\t" << session.endpoint
                    << L"\t" << (session.active ? L"playing" : L"idle") << L'\n';
            }
            return 0;
        }
        if (command == L"route" && (argc == 4 || argc == 5)) {
            const auto output = openEndpoint(enumerator.Get(), argv[3]);
            return route(parseNumber(argv[2]), readEndpoint(output.Get()), argc == 5 ? parseNumber(argv[4]) : 0);
        }
        if (command == L"engine" && (argc == 4 || argc == 5)) {
            const auto output = openEndpoint(enumerator.Get(), argv[3]);
            const auto ep = readEndpoint(output.Get());
            const DWORD pid = parseNumber(argv[2]);
            const DWORD seconds = argc == 5 ? parseNumber(argv[4]) : 10;
            RoutingEngine engine;
            RouteConfig cfg;
            cfg.sourceKind = SourceKind::App;
            cfg.sourcePid = pid;
            cfg.destEndpointId = ep.id;
            cfg.destName = ep.name;
            const auto id = engine.addRoute(std::move(cfg));
            std::wcout << L"Routing to " << ep.name << L" via RoutingEngine (" << toWide(id) << L")" << std::endl;
            const auto deadline = GetTickCount64() + 1000ULL * seconds;
            while (GetTickCount64() < deadline) Sleep(200);
            engine.removeRoute(id);
            std::wcout << L"Route stopped." << std::endl;
            return 0;
        }
        usage();
        return 2;
    } catch (const AudioError& error) {
        std::wcerr << describe(error) << L'\n';
        return 1;
    }
}
