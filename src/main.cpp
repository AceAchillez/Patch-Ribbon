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
        << L"  patch-ribbon sum <pid1> <pid2> \"<output ID>\" [seconds]\n"
        << L"  patch-ribbon mute <app PID> \"<output ID>\" <0|1>\n"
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

int runEngineRoutes(const std::vector<DWORD>& pids, const Endpoint& ep, DWORD seconds) {
    EngineOptions opts;
    opts.persistState = false; // Never touch desktop user state from CLI/tests
    RoutingEngine engine(opts);

    std::vector<std::string> ids;
    for (DWORD pid : pids) {
        RouteConfig cfg;
        cfg.sourceKind = SourceKind::App;
        cfg.sourcePid = pid;
        cfg.destEndpointId = ep.id;
        cfg.destName = ep.name;
        ids.push_back(engine.addRoute(std::move(cfg)));
    }

    // Wait up to 4 s for real stream readiness before announcing "Routing to"
    const ULONGLONG readyDeadline = GetTickCount64() + 4000;
    bool allReady = false;
    while (GetTickCount64() < readyDeadline) {
        allReady = true;
        for (const auto& id : ids) {
            std::wstring err;
            if (engine.hasRouteError(id, err)) {
                std::wcerr << L"Engine error: " << err << std::endl;
                return 1;
            }
            if (!engine.isRouteRunning(id)) allReady = false;
        }
        if (allReady) break;
        Sleep(50);
    }
    if (!allReady) {
        std::wcerr << L"Timed out waiting for RoutingEngine streams to become ready." << std::endl;
        return 1;
    }

    std::wcout << L"Routing to " << ep.name << L" via RoutingEngine (" << ids.size() << L" route(s))" << std::endl;
    const auto deadline = GetTickCount64() + 1000ULL * seconds;
    while (GetTickCount64() < deadline) {
        for (const auto& id : ids) {
            std::wstring err;
            if (engine.hasRouteError(id, err)) {
                std::wcerr << L"Engine fault: " << err << std::endl;
                return 1;
            }
        }
        Sleep(150);
    }
    for (const auto& id : ids) engine.removeRoute(id);
    std::wcout << L"Route stopped." << std::endl;
    return 0;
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
        if (command == L"mute" && argc == 5) {
            const DWORD pid = parseNumber(argv[2]);
            const std::wstring epId = argv[3];
            const bool doMute = std::wstring_view(argv[4]) == L"1";
            const bool ok = setSessionMute(enumerator.Get(), pid, epId, doMute);
            std::wcout << (ok ? L"OK" : L"NOT_FOUND") << std::endl;
            return ok ? 0 : 1;
        }
        if (command == L"engine" && (argc == 4 || argc == 5)) {
            const auto output = openEndpoint(enumerator.Get(), argv[3]);
            return runEngineRoutes({parseNumber(argv[2])}, readEndpoint(output.Get()),
                argc == 5 ? parseNumber(argv[4]) : 10);
        }
        if (command == L"sum" && (argc == 5 || argc == 6)) {
            const auto output = openEndpoint(enumerator.Get(), argv[4]);
            return runEngineRoutes({parseNumber(argv[2]), parseNumber(argv[3])}, readEndpoint(output.Get()),
                argc == 6 ? parseNumber(argv[5]) : 10);
        }
        usage();
        return 2;
    } catch (const AudioError& error) {
        std::wcerr << describe(error) << L'\n';
        return 1;
    }
}
