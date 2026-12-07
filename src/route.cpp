#include "route.hpp"

#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace patch_ribbon {
void Peaks::raise(std::atomic<float>& peak, float value) {
    float previous = peak.load(std::memory_order_relaxed);
    while (value > previous && !peak.compare_exchange_weak(previous, value, std::memory_order_relaxed)) {}
}

void Peaks::report(Stereo peak) {
    raise(left, peak.left);
    raise(right, peak.right);
}

Stereo Peaks::take() {
    return {left.exchange(0, std::memory_order_relaxed), right.exchange(0, std::memory_order_relaxed)};
}

void RouteStatus::update(std::wstring message) {
    const std::lock_guard lock(mutex);
    updates.push_back(std::move(message));
}

std::vector<std::wstring> RouteStatus::takeUpdates() {
    const std::lock_guard lock(mutex);
    std::vector<std::wstring> pending;
    pending.swap(updates);
    return pending;
}

namespace {
bool includesRouter(DWORD source) {
    DWORD pid = GetCurrentProcessId();
    if (source == pid) return true;
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (snapshot.get() == INVALID_HANDLE_VALUE) {
        snapshot.release();
        check(HRESULT_FROM_WIN32(GetLastError()), L"Check the source process tree");
    }
    for (unsigned depth = 0; pid && depth < 64; ++depth) {
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (!Process32FirstW(snapshot.get(), &entry)) break;
        while (entry.th32ProcessID != pid) {
            if (!Process32NextW(snapshot.get(), &entry)) return false;
        }
        pid = entry.th32ParentProcessID;
        if (pid == source) return true;
    }
    return false;
}

class StereoQueue {
public:
    void clear() { read = 0; write = 0; count = 0; primed = false; }

    void push(const std::int16_t* data, UINT32 frames, RouteStatus& status) {
        if (frames > samples.size() - count) {
            clear();
            ++status.overruns;
        }
        if (frames > samples.size()) return;
        Stereo peak{};
        for (UINT32 index = 0; index < frames; ++index) {
            const Stereo frame = data ? Stereo{data[index * 2] / 32768.f, data[index * 2 + 1] / 32768.f}
                                      : Stereo{};
            samples[write] = frame;
            write = (write + 1) % samples.size();
            peak.left = std::max(peak.left, std::abs(frame.left));
            peak.right = std::max(peak.right, std::abs(frame.right));
        }
        count += frames;
        status.input.report(peak);
    }

    DWORD pop(Stereo* destination, UINT32 frames, RouteStatus& status) {
        if (!primed) primed = count >= std::max<std::size_t>(2048, frames);
        if (!primed) return AUDCLNT_BUFFERFLAGS_SILENT;
        const auto available = std::min<std::size_t>(count, frames);
        Stereo peak{};
        for (std::size_t index = 0; index < available; ++index) {
            const Stereo frame = samples[read];
            destination[index] = frame;
            read = (read + 1) % samples.size();
            peak.left = std::max(peak.left, std::abs(frame.left));
            peak.right = std::max(peak.right, std::abs(frame.right));
        }
        count -= available;
        if (available < frames) {
            std::fill(destination + available, destination + frames, Stereo{});
            primed = false;
            ++status.underruns;
        }
        status.output.report(peak);
        return 0;
    }

private:
    std::array<Stereo, 8192> samples{};
    std::size_t read = 0;
    std::size_t write = 0;
    std::size_t count = 0;
    bool primed = false;
};

void pumpCapture(IAudioCaptureClient* capture, StereoQueue& queue, RouteStatus& status) {
    // Bound each drain so a busy source cannot starve the output or cancellation.
    for (unsigned packet = 0; packet < 32; ++packet) {
        UINT32 frames = 0;
        check(capture->GetNextPacketSize(&frames), L"Read source packet size");
        if (!frames) return;
        BYTE* data = nullptr;
        DWORD flags = 0;
        check(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr), L"Read source samples");
        if (flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) {
            queue.clear();
            ++status.discontinuities;
        }
        queue.push(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : reinterpret_cast<const std::int16_t*>(data),
            frames, status);
        check(capture->ReleaseBuffer(frames), L"Release source packet");
    }
}

enum class RouteExit { stopped, sourceExited, outputLost };

RouteExit stream(DWORD pid, HANDLE source, HANDLE stop, IMMDeviceEnumerator* enumerator,
    const Endpoint& output, RouteStatus& status) {
    const auto device = openEndpoint(enumerator, output.id);
    Renderer renderer(device.Get());
    const auto captureEvent = makeEvent();
    const auto captureClient = activateProcessCapture(pid, stop);
    if (!captureClient) return RouteExit::stopped;
    if (WaitForSingleObject(source, 0) == WAIT_OBJECT_0) return RouteExit::sourceExited;
    const auto format = captureFormat();
    check(captureClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK |
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, &format, nullptr), L"Initialize selected app capture");
    check(captureClient->SetEventHandle(captureEvent.get()), L"Set source event");
    ComPtr<IAudioCaptureClient> capture;
    check(captureClient->GetService(IID_PPV_ARGS(&capture)), L"Get source buffer service");
    StereoQueue queue;
    renderer.start();
    check(captureClient->Start(), L"Start selected app capture");
    status.update(L"Routing to " + output.name + L" | 44100 Hz stereo | output mix " +
        std::to_wstring(renderer.mixRate) + L" Hz | render buffer " + std::to_wstring(renderer.bufferFrames) + L" frames");

    const HANDLE events[] = {stop, source, renderer.event.get(), captureEvent.get()};
    ULONGLONG checkAt = GetTickCount64() + 500;
    for (;;) {
        const DWORD event = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 100);
        if (event == WAIT_OBJECT_0 || event == WAIT_OBJECT_0 + 1) {
            captureClient->Stop();
            return event == WAIT_OBJECT_0 ? RouteExit::stopped : RouteExit::sourceExited;
        }
        if (event == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for audio events");
        // Poll as well so a missing endpoint is noticed even if WASAPI stops signalling.
        if (GetTickCount64() >= checkAt) {
            if (!isEndpointActive(enumerator, output.id)) return RouteExit::outputLost;
            checkAt = GetTickCount64() + 500;
        }
        pumpCapture(capture.Get(), queue, status);
        if (event == WAIT_OBJECT_0 + 2 || event == WAIT_TIMEOUT) {
            const auto frames = renderer.available();
            if (!frames) continue;
            BYTE* buffer = nullptr;
            check(renderer.render->GetBuffer(frames, &buffer), L"Get selected output buffer");
            const auto flags = queue.pop(reinterpret_cast<Stereo*>(buffer), frames, status);
            check(renderer.render->ReleaseBuffer(frames, flags), L"Submit selected output samples");
        }
    }
}

void runWorker(DWORD pid, HANDLE source, HANDLE stop, const Endpoint& output, RouteStatus& status) {
    try {
        const Apartment apartment;
        auto enumerator = makeEnumerator();
        bool waiting = false;
        const HANDLE events[] = {stop, source};
        for (;;) {
            const auto event = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, waiting ? 250 : 0);
            if (event == WAIT_OBJECT_0) return;
            if (event == WAIT_OBJECT_0 + 1) break;
            if (event == WAIT_FAILED) check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for route control events");
            try {
                if (isEndpointActive(enumerator.Get(), output.id)) {
                    switch (stream(pid, source, stop, enumerator.Get(), output, status)) {
                    case RouteExit::stopped: return;
                    case RouteExit::sourceExited: status.update(L"Source app exited. Select its new PID to route again."); return;
                    case RouteExit::outputLost: waiting = false; break;
                    }
                }
                if (!waiting) status.update(L"Output unavailable. Waiting for " + output.name + L".");
            } catch (const AudioError& error) {
                if (!endpointLost(error.code)) throw;
                if (!waiting) status.update(L"Output unavailable. Waiting for " + output.name + L". " + describe(error));
            }
            waiting = true;
        }
        status.update(L"Source app exited. Select its new PID to route again.");
    } catch (const AudioError& error) {
        status.update(L"Route error: " + describe(error));
        status.failed = true;
    }
}

Handle openSource(DWORD pid) {
    if (includesRouter(pid)) check(E_INVALIDARG, L"Select an app process tree that excludes Patch Ribbon");
    Handle source(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!source) check(HRESULT_FROM_WIN32(GetLastError()), L"Open selected app process");
    return source;
}
}

RoutingSession::RoutingSession(DWORD pid, const Endpoint& endpoint)
    : source(openSource(pid)), stop(makeEvent(true)), finished(makeEvent(true)),
      sourceName(processName(source.get())), worker([this, pid, endpoint] {
          runWorker(pid, source.get(), stop.get(), endpoint, status);
          SetEvent(finished.get());
      }) {}

RoutingSession::~RoutingSession() {
    requestStop();
    worker.join();
}

bool RoutingSession::isFinished() const {
    return WaitForSingleObject(finished.get(), 0) == WAIT_OBJECT_0;
}

bool RoutingSession::sourceExited() const {
    return WaitForSingleObject(source.get(), 0) == WAIT_OBJECT_0;
}

void RoutingSession::requestStop() {
    SetEvent(stop.get());
}
}
