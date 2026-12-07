#include "wasapi.hpp"

#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <numbers>

namespace {
using namespace patch_ribbon;
constexpr std::array<double, 4> frequencies{557, 911, 1337, 1777};
constexpr double tau = 2 * std::numbers::pi;

void play(IMMDevice* device, unsigned seconds, bool decoy) {
    Renderer renderer(device);
    const auto deadline = GetTickCount64() + 1000ULL * seconds;
    unsigned index = 0;
    renderer.start();
    while (GetTickCount64() < deadline) {
        if (WaitForSingleObject(renderer.event.get(), 1000) != WAIT_OBJECT_0) {
            check(HRESULT_FROM_WIN32(ERROR_TIMEOUT), L"Wait for tone output");
        }
        const UINT32 frames = renderer.available();
        if (!frames) continue;
        BYTE* buffer = nullptr;
        check(renderer.render->GetBuffer(frames, &buffer), L"Get tone buffer");
        auto* samples = reinterpret_cast<Stereo*>(buffer);
        for (UINT32 frame = 0; frame < frames; ++frame) {
            const unsigned band = decoy ? 2 : 0;
            const double time = static_cast<double>(index) / sampleRate;
            samples[frame] = {static_cast<float>(.025 * std::sin(tau * frequencies[band] * time)),
                static_cast<float>(.018 * std::sin(tau * frequencies[band + 1] * time))};
            index = (index + 1) % sampleRate;
        }
        check(renderer.render->ReleaseBuffer(frames, 0), L"Submit tone buffer");
    }
}

class Analyzer {
public:
    explicit Analyzer(unsigned rate) : rate(rate) {}

    void add(const Stereo* samples, UINT32 frames) {
        for (UINT32 index = 0; index < frames; ++index) {
            const auto [left, right] = samples ? samples[index] : Stereo{};
            for (std::size_t bin = 0; bin < frequencies.size(); ++bin) {
                const double phase = tau * frequencies[bin] * frameInWindow / rate;
                const double cosine = std::cos(phase);
                const double sine = std::sin(phase);
                auto& value = energy[bin];
                value.leftCos += left * cosine;
                value.leftSin += left * sine;
                value.rightCos += right * cosine;
                value.rightSin += right * sine;
            }
            if (++frameInWindow == rate) publish();
        }
    }

    unsigned windows = 0;

private:
    struct Projection { double leftCos, leftSin, rightCos, rightSin; };
    std::array<Projection, frequencies.size()> energy{};
    unsigned rate;
    unsigned frameInWindow = 0;

    void publish() {
        std::wcout << L"Window " << ++windows;
        for (std::size_t bin = 0; bin < frequencies.size(); ++bin) {
            const auto& value = energy[bin];
            std::wcout << std::fixed << std::setprecision(6) << L" | " << frequencies[bin]
                << L"Hz L=" << 2 * std::hypot(value.leftCos, value.leftSin) / rate
                << L" R=" << 2 * std::hypot(value.rightCos, value.rightSin) / rate;
        }
        std::wcout << std::endl;
        frameInWindow = 0;
        energy = {};
    }
};

void probe(IMMDevice* device, unsigned seconds) {
    const auto event = makeEvent();
    const auto client = endpointClient(device);
    const auto mix = getMixFormat(client.Get());
    if (!isStereo(*mix, true)) check(AUDCLNT_E_UNSUPPORTED_FORMAT, L"Probe requires a stereo float endpoint mix");
    check(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK |
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0, 0, mix.get(), nullptr), L"Initialize endpoint measurement");
    check(client->SetEventHandle(event.get()), L"Set endpoint measurement event");
    ComPtr<IAudioCaptureClient> capture;
    check(client->GetService(IID_PPV_ARGS(&capture)), L"Get endpoint measurement buffer");
    const auto deadline = GetTickCount64() + 1000ULL * seconds;
    Analyzer analyzer(mix->nSamplesPerSec);
    std::wcout << L"Probing " << readEndpoint(device).name << L" | " << mix->nSamplesPerSec << L" Hz" << std::endl;
    check(client->Start(), L"Start endpoint measurement");
    while (GetTickCount64() < deadline) {
        if (WaitForSingleObject(event.get(), 100) == WAIT_FAILED) {
            check(HRESULT_FROM_WIN32(GetLastError()), L"Wait for endpoint measurement");
        }
        for (unsigned packet = 0; packet < 32; ++packet) {
            UINT32 frames = 0;
            check(capture->GetNextPacketSize(&frames), L"Read endpoint packet size");
            if (!frames) break;
            BYTE* buffer = nullptr;
            DWORD flags = 0;
            check(capture->GetBuffer(&buffer, &frames, &flags, nullptr, nullptr), L"Read endpoint samples");
            analyzer.add(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : reinterpret_cast<const Stereo*>(buffer), frames);
            check(capture->ReleaseBuffer(frames), L"Release endpoint samples");
        }
    }
    client->Stop();
    if (!analyzer.windows) check(E_FAIL, L"Endpoint measurement returned fewer than one second of samples");
}
}

int wmain(int argc, wchar_t* argv[]) {
    try {
        const std::wstring_view command = argc > 1 ? argv[1] : L"";
        if (argc != 4 || (command != L"selected" && command != L"decoy" && command != L"probe")) {
            std::wcerr << L"Usage: patch-ribbon-signal <selected|decoy|probe> \"<output ID>\" <seconds>\n";
            return 2;
        }
        const Apartment apartment;
        const auto enumerator = makeEnumerator();
        const auto device = openEndpoint(enumerator.Get(), argv[2]);
        const auto seconds = parseNumber(argv[3]);
        if (command == L"probe") probe(device.Get(), seconds);
        else play(device.Get(), seconds, command == L"decoy");
        return 0;
    } catch (const AudioError& error) {
        std::wcerr << describe(error) << L'\n';
        return 1;
    }
}
