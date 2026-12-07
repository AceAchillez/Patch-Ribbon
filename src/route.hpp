#pragma once

#include "wasapi.hpp"

#include <atomic>
#include <mutex>
#include <thread>

namespace patch_ribbon {
struct Peaks {
    void report(Stereo peak);
    Stereo take();

private:
    static void raise(std::atomic<float>& peak, float value);
    std::atomic<float> left{0};
    std::atomic<float> right{0};
};

struct RouteStatus {
    Peaks input;
    Peaks output;
    std::atomic<unsigned> underruns{0};
    std::atomic<unsigned> overruns{0};
    std::atomic<unsigned> discontinuities{0};
    std::atomic<bool> failed{false};

    void update(std::wstring message);
    std::vector<std::wstring> takeUpdates();

private:
    std::mutex mutex;
    std::vector<std::wstring> updates;
};

class RoutingSession {
public:
    RoutingSession(DWORD pid, const Endpoint& endpoint);
    ~RoutingSession();
    RoutingSession(const RoutingSession&) = delete;
    RoutingSession& operator=(const RoutingSession&) = delete;

    HANDLE stopEvent() const { return stop.get(); }
    HANDLE finishedEvent() const { return finished.get(); }
    bool isFinished() const;
    bool sourceExited() const;
    void requestStop();
    const std::wstring& app() const { return sourceName; }

    RouteStatus status;

private:
    Handle source;
    Handle stop;
    Handle finished;
    std::wstring sourceName;
    std::thread worker;
};
}
