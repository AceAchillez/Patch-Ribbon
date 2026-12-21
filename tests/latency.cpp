// patch-ribbon-latency: measures the delay a Patch Ribbon route adds on real devices.
//
// It plays a short, quiet chirp twice a second, records the mix of each endpoint the
// audio passes through (WASAPI loopback), finds every chirp with a matched filter and
// compares device timestamps. Each stream's sample clock is fitted against the
// performance counter, so results are not quantized to the 10 ms packet size.
//
//   patch-ribbon-latency devices
//   patch-ribbon-latency selftest
//   patch-ribbon-latency app    "<play output>" "<destination output>" [options]
//   patch-ribbon-latency device "<play output>" "<source input>" "<destination output>" [options]
//
// app     An app route. A helper process plays the chirps on the play output. Patch Ribbon
//         captures that process and renders it on the destination. The result is the chirp
//         in the destination mix minus the same chirp in the play-output mix.
// device  A device route. The play output must feed the source input: the playback and
//         recording sides of a virtual cable, or a wired loop. Reports play mix to
//         destination mix (total), play mix to source capture (the loop on its own) and
//         source capture to destination mix (the route).
//
// An endpoint is its full ID or any unique part of its name.
// Options: --seconds N (12)  --level dB (-30)  --warmup S (2)  --external  --force  --verbose
//   --external  measure a route the running Patch Ribbon app already holds; create none
//   --force     play into a source that another app is recording from right now
//
// Both ends are measured where Windows mixes them, so the figures exclude the output
// hardware's own latency, which is the same for every app that plays to that device.

#include "engine.hpp"

#include <audiopolicy.h>
#include <fcntl.h>
#include <io.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <random>
#include <thread>

namespace {
using namespace patch_ribbon;

constexpr double tau = 2 * std::numbers::pi;
constexpr double probeSeconds = 0.008;
constexpr double periodSeconds = 0.5;
constexpr double chirpStartHz = 1500.0;
constexpr double chirpEndHz = 6500.0;

double chirpPhase(double t) {
    return tau * (chirpStartHz * t + 0.5 * (chirpEndHz - chirpStartHz) * t * t / probeSeconds);
}
double chirpWindow(double t) { return 0.5 - 0.5 * std::cos(tau * t / probeSeconds); }
// The probe at t seconds after its start; silent outside its 8 ms.
double probeValue(double t) {
    if (t < 0 || t >= probeSeconds) return 0.0;
    return chirpWindow(t) * std::cos(chirpPhase(t));
}

struct Options {
    double seconds = 12;
    double levelDb = -30;
    double warmup = 2;
    bool external = false;
    bool force = false;
    bool verbose = false;
};

struct Packet {
    std::size_t start = 0;  // index of its first frame in Recording::samples
    uint64_t position = 0;  // device frame counter of that frame
    uint64_t qpc = 0;       // performance counter, 100 ns units
    uint32_t frames = 0;
    bool stampValid = true;
};

struct Recording {
    std::wstring label;
    unsigned rate = 0;
    std::vector<float> samples; // channels 1 and 2 averaged
    std::vector<Packet> packets;
    unsigned discontinuities = 0;
    std::wstring error;
};

// Records one endpoint on its own thread until stopped.
class Tap {
public:
    Tap(IMMDevice* device, bool loopback, std::wstring label) : client(endpointClient(device)) {
        recording.label = std::move(label);
        const auto mix = getMixFormat(client.Get());
        format = classifyWaveFormat(*mix, sizeof(WAVEFORMATEX) + mix->cbSize);
        if (format.kind == PcmSampleKind::Unknown || !format.channels) {
            check(AUDCLNT_E_UNSUPPORTED_FORMAT, L"Read the endpoint mix format");
        }
        recording.rate = format.sampleRate;
        check(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
            (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0) | AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            10'000'000, 0, mix.get(), nullptr), L"Initialize measurement capture");
        check(client->SetEventHandle(event.get()), L"Set measurement capture event");
        check(client->GetService(IID_PPV_ARGS(&capture)), L"Get measurement capture buffer");
        recording.samples.reserve(static_cast<std::size_t>(recording.rate) * 30);
        check(client->Start(), L"Start measurement capture");
        worker = std::thread([this] { run(); });
    }
    ~Tap() { stop(); }
    Tap(const Tap&) = delete;
    Tap& operator=(const Tap&) = delete;

    void stop() {
        SetEvent(stopEvent.get());
        if (worker.joinable()) worker.join();
        if (client) client->Stop();
    }

    Recording recording;

private:
    void run() {
        try {
            const Apartment apartment;
            std::vector<float> decoded;
            const HANDLE events[] = {stopEvent.get(), event.get()};
            for (;;) {
                const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 200);
                if (wait == WAIT_OBJECT_0) return;
                for (;;) {
                    UINT32 frames = 0;
                    check(capture->GetNextPacketSize(&frames), L"Read measurement packet size");
                    if (!frames) break;
                    BYTE* data = nullptr;
                    DWORD flags = 0;
                    UINT64 position = 0, qpc = 0;
                    check(capture->GetBuffer(&data, &frames, &flags, &position, &qpc), L"Read measurement samples");
                    Packet packet;
                    packet.start = recording.samples.size();
                    packet.position = position;
                    packet.qpc = qpc;
                    packet.frames = frames;
                    packet.stampValid = !(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) && qpc != 0;
                    if ((flags & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) && !recording.packets.empty()) {
                        ++recording.discontinuities;
                    }
                    if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !data) {
                        recording.samples.insert(recording.samples.end(), frames, 0.0f);
                    } else {
                        const float* samples = reinterpret_cast<const float*>(data);
                        if (format.kind != PcmSampleKind::Float32) {
                            decoded.resize(static_cast<std::size_t>(frames) * format.channels);
                            decodePcmToFloat(format.kind, data, frames, format.channels, format.blockAlign, decoded.data());
                            samples = decoded.data();
                        }
                        for (UINT32 frame = 0; frame < frames; ++frame) {
                            const float* at = samples + static_cast<std::size_t>(frame) * format.channels;
                            recording.samples.push_back(format.channels > 1 ? 0.5f * (at[0] + at[1]) : at[0]);
                        }
                    }
                    recording.packets.push_back(packet);
                    check(capture->ReleaseBuffer(frames), L"Release measurement samples");
                }
            }
        } catch (const AudioError& error) {
            recording.error = describe(error);
        }
    }

    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    WaveFormatInfo format;
    Handle event = makeEvent();
    Handle stopEvent = makeEvent(true);
    std::thread worker;
};

// Plays the probe train on an output until the deadline or the stop event.
void playProbes(IMMDevice* device, double seconds, double levelDb, HANDLE stop) {
    const MmcssGuard mmcss(L"Pro Audio");
    Renderer renderer(device, engineSampleRate, lowLatencyRenderDuration, true);
    const unsigned channels = std::max(1u, renderer.renderChannels);
    const double rate = renderer.renderRate;
    const uint64_t periodFrames = static_cast<uint64_t>(std::llround(periodSeconds * rate));
    const double level = std::pow(10.0, levelDb / 20.0);
    std::vector<float> scratch(static_cast<std::size_t>(renderer.bufferFrames) * channels);
    const HANDLE events[] = {stop, renderer.event.get()};
    const auto deadline = GetTickCount64() + static_cast<ULONGLONG>(seconds * 1000.0);
    uint64_t index = 0;
    renderer.start();
    while (GetTickCount64() < deadline) {
        const DWORD wait = WaitForMultipleObjects(ARRAYSIZE(events), events, FALSE, 200);
        if (wait == WAIT_OBJECT_0) return;
        const UINT32 frames = renderer.available();
        if (!frames) continue;
        BYTE* buffer = nullptr;
        check(renderer.render->GetBuffer(frames, &buffer), L"Get probe buffer");
        std::fill_n(scratch.begin(), static_cast<std::size_t>(frames) * channels, 0.0f);
        for (UINT32 frame = 0; frame < frames; ++frame, ++index) {
            const float value = static_cast<float>(level * probeValue(static_cast<double>(index % periodFrames) / rate));
            scratch[static_cast<std::size_t>(frame) * channels] = value;
            if (channels > 1) scratch[static_cast<std::size_t>(frame) * channels + 1] = value;
        }
        renderer.writeFloatFrames(buffer, scratch.data(), frames);
        check(renderer.render->ReleaseBuffer(frames, 0), L"Submit probe buffer");
    }
}

// Maps a stream's sample counter to seconds on the shared performance-counter timeline.
struct Clock {
    bool valid = false;
    bool devicePositions = false;
    double origin = 0;    // device frame the fit is centred on
    double slope = 0;     // seconds per frame
    double intercept = 0; // seconds since `epoch` at `origin`
    double jitterMs = 0;  // RMS distance of packet stamps from the fitted line
};

double framePosition(const Recording& r, const Clock& clock, double index) {
    if (!clock.devicePositions || r.packets.empty()) return index;
    auto it = std::upper_bound(r.packets.begin(), r.packets.end(), index,
        [](double value, const Packet& p) { return value < static_cast<double>(p.start); });
    if (it != r.packets.begin()) --it;
    return static_cast<double>(it->position) + (index - static_cast<double>(it->start));
}

double timeOf(const Recording& r, const Clock& clock, double index) {
    return clock.intercept + clock.slope * (framePosition(r, clock, index) - clock.origin);
}

Clock fitClock(const Recording& r, uint64_t epoch) {
    Clock clock;
    if (r.packets.size() < 8 || !r.rate) return clock;
    // Device positions survive dropped packets. Use them when the driver reports them sanely.
    const auto& first = r.packets.front();
    const auto& last = r.packets.back();
    bool increasing = true;
    for (std::size_t i = 1; i < r.packets.size() && increasing; ++i) {
        increasing = r.packets[i].position > r.packets[i - 1].position;
    }
    const double span = static_cast<double>(last.position + last.frames) - static_cast<double>(first.position);
    const double recorded = static_cast<double>(r.samples.size());
    clock.devicePositions = increasing && span >= 0.98 * recorded && span <= 1.5 * recorded;

    std::vector<double> xs, ys;
    for (const auto& p : r.packets) {
        if (!p.stampValid || p.qpc < epoch) continue;
        xs.push_back(clock.devicePositions ? static_cast<double>(p.position) : static_cast<double>(p.start));
        ys.push_back(static_cast<double>(p.qpc - epoch) * 1e-7);
    }
    if (xs.size() < 8) return clock;
    clock.origin = xs[xs.size() / 2];
    for (auto& x : xs) x -= clock.origin;

    std::vector<char> keep(xs.size(), 1);
    const double nominal = 1.0 / r.rate;
    for (int pass = 0; pass < 2; ++pass) {
        double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (std::size_t i = 0; i < xs.size(); ++i) {
            if (!keep[i]) continue;
            ++n; sx += xs[i]; sy += ys[i]; sxx += xs[i] * xs[i]; sxy += xs[i] * ys[i];
        }
        const double denominator = n * sxx - sx * sx;
        if (n < 8 || denominator <= 0) return clock;
        clock.slope = (n * sxy - sx * sy) / denominator;
        clock.intercept = (sy - clock.slope * sx) / n;
        if (std::abs(clock.slope * r.rate - 1.0) > 0.01) {
            // Stamps too erratic to carry a rate. Keep the nominal rate and fit the offset only.
            std::vector<double> offsets;
            for (std::size_t i = 0; i < xs.size(); ++i) offsets.push_back(ys[i] - nominal * xs[i]);
            std::nth_element(offsets.begin(), offsets.begin() + offsets.size() / 2, offsets.end());
            clock.slope = nominal;
            clock.intercept = offsets[offsets.size() / 2];
        }
        double squares = 0, kept = 0;
        for (std::size_t i = 0; i < xs.size(); ++i) {
            if (!keep[i]) continue;
            const double residual = ys[i] - (clock.intercept + clock.slope * xs[i]);
            squares += residual * residual;
            ++kept;
        }
        const double sigma = std::sqrt(squares / kept);
        clock.jitterMs = sigma * 1000.0;
        if (pass == 0) {
            const double limit = std::max(3.0 * sigma, 0.0005);
            for (std::size_t i = 0; i < xs.size(); ++i) {
                keep[i] = std::abs(ys[i] - (clock.intercept + clock.slope * xs[i])) <= limit;
            }
        }
    }
    clock.valid = true;
    return clock;
}

struct Hit {
    double index = 0;    // fractional sample index where the probe starts
    double strength = 0; // matched-filter envelope at that point
};

// Finds probe starts with a quadrature matched filter, which is insensitive to the phase
// shifts and polarity changes a resampler or a driver may add.
std::vector<Hit> findProbes(const std::vector<float>& x, unsigned rate, double& noise, double& strongest) {
    noise = strongest = 0;
    const std::size_t length = static_cast<std::size_t>(std::llround(probeSeconds * rate));
    if (!rate || x.size() <= length + 2) return {};
    std::vector<float> inPhase(length), quadrature(length);
    for (std::size_t j = 0; j < length; ++j) {
        const double t = static_cast<double>(j) / rate;
        inPhase[j] = static_cast<float>(chirpWindow(t) * std::cos(chirpPhase(t)));
        quadrature[j] = static_cast<float>(chirpWindow(t) * std::sin(chirpPhase(t)));
    }
    const auto envelope = [&](std::size_t lag) {
        double i = 0, q = 0;
        const float* at = x.data() + lag;
        for (std::size_t j = 0; j < length; ++j) {
            i += static_cast<double>(at[j]) * inPhase[j];
            q += static_cast<double>(at[j]) * quadrature[j];
        }
        return std::sqrt(i * i + q * q);
    };
    const std::size_t lags = x.size() - length;
    const std::size_t stride = std::max<std::size_t>(1, rate / 48000); // envelope peak is ~0.2 ms wide
    std::vector<float> coarse;
    coarse.reserve(lags / stride + 1);
    for (std::size_t lag = 0; lag < lags; lag += stride) coarse.push_back(static_cast<float>(envelope(lag)));
    strongest = *std::max_element(coarse.begin(), coarse.end());
    {
        std::vector<float> sorted(coarse);
        std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
        noise = sorted[sorted.size() / 2];
    }
    if (strongest <= 0 || strongest < 10.0 * noise) return {};
    const double threshold = std::max(0.3 * strongest, 6.0 * noise);
    const std::size_t gap = static_cast<std::size_t>(0.2 * rate) / stride;

    std::vector<Hit> hits;
    for (std::size_t c = 0; c < coarse.size();) {
        if (coarse[c] < threshold) { ++c; continue; }
        std::size_t best = c, lastAbove = c, end = c + 1;
        for (; end < coarse.size() && end - lastAbove <= gap; ++end) {
            if (coarse[end] < threshold) continue;
            lastAbove = end;
            if (coarse[end] > coarse[best]) best = end;
        }
        const std::size_t centre = best * stride;
        const std::size_t low = centre > 2 * stride ? centre - 2 * stride : 0;
        const std::size_t high = std::min(lags - 1, centre + 2 * stride);
        std::size_t peak = centre;
        double peakValue = 0;
        for (std::size_t lag = low; lag <= high; ++lag) {
            const double value = envelope(lag);
            if (value > peakValue) { peakValue = value; peak = lag; }
        }
        double fraction = 0;
        if (peak > 0 && peak + 1 < lags) {
            const double before = envelope(peak - 1), after = envelope(peak + 1);
            const double curvature = before - 2 * peakValue + after;
            if (curvature < 0) fraction = std::clamp(0.5 * (before - after) / curvature, -0.5, 0.5);
        }
        hits.push_back({static_cast<double>(peak) + fraction, peakValue});
        c = end;
    }
    return hits;
}

struct Located {
    Clock clock;
    std::vector<double> times;     // seconds since epoch, one per probe found
    std::vector<double> strengths;
    double noise = 0;
    double strongest = 0;
};

Located locate(const Recording& r, uint64_t epoch) {
    Located out;
    out.clock = fitClock(r, epoch);
    if (!out.clock.valid) return out;
    for (const auto& hit : findProbes(r.samples, r.rate, out.noise, out.strongest)) {
        out.times.push_back(timeOf(r, out.clock, hit.index));
        out.strengths.push_back(hit.strength);
    }
    return out;
}

// The reference stream carries only the probe train, so anything off its 0.5 s grid is
// other audio that happened to look like a chirp.
void keepPeriodic(Located& located, double tolerance) {
    std::size_t bestCount = 0;
    double bestPhase = 0;
    const auto distance = [](double a, double b) {
        const double d = std::abs(a - b);
        return std::min(d, periodSeconds - d);
    };
    std::vector<double> phases;
    for (double t : located.times) phases.push_back(std::fmod(t, periodSeconds));
    for (double candidate : phases) {
        std::size_t count = 0;
        for (double phase : phases) count += distance(candidate, phase) <= tolerance;
        if (count > bestCount) { bestCount = count; bestPhase = candidate; }
    }
    std::vector<double> times, strengths;
    for (std::size_t i = 0; i < phases.size(); ++i) {
        if (distance(bestPhase, phases[i]) > tolerance) continue;
        times.push_back(located.times[i]);
        strengths.push_back(located.strengths[i]);
    }
    located.times = std::move(times);
    located.strengths = std::move(strengths);
}

// Delay from each reference probe to the strongest probe that follows it in `to`.
std::vector<double> pairDelays(const Located& from, const Located& to, double notBefore) {
    std::vector<double> delays;
    for (double start : from.times) {
        if (start < notBefore) continue;
        double best = 0, bestStrength = -1;
        for (std::size_t i = 0; i < to.times.size(); ++i) {
            const double delay = to.times[i] - start;
            if (delay < -0.002 || delay > periodSeconds - 0.05) continue;
            if (to.strengths[i] > bestStrength) { bestStrength = to.strengths[i]; best = delay; }
        }
        if (bestStrength >= 0) delays.push_back(best * 1000.0);
    }
    return delays;
}

struct Stats {
    std::size_t count = 0;
    double min = 0, median = 0, p95 = 0, max = 0, mean = 0;
};

Stats summarize(std::vector<double> values) {
    Stats s;
    s.count = values.size();
    if (values.empty()) return s;
    std::sort(values.begin(), values.end());
    s.min = values.front();
    s.max = values.back();
    s.median = values.size() % 2 ? values[values.size() / 2]
        : 0.5 * (values[values.size() / 2 - 1] + values[values.size() / 2]);
    s.p95 = values[std::min(values.size() - 1, static_cast<std::size_t>(std::ceil(0.95 * values.size())) - 1)];
    for (double v : values) s.mean += v;
    s.mean /= static_cast<double>(values.size());
    return s;
}

Json statsJson(const Stats& s) {
    Json j = Json::object();
    j["count"] = static_cast<unsigned>(s.count);
    j["minMs"] = s.min;
    j["medianMs"] = s.median;
    j["p95Ms"] = s.p95;
    j["maxMs"] = s.max;
    j["meanMs"] = s.mean;
    return j;
}

void printStats(const wchar_t* label, const Stats& s) {
    std::wcout << L"  " << std::left << std::setw(32) << label << std::right << std::fixed << std::setprecision(2)
        << L" median " << std::setw(7) << s.median << L"   min " << std::setw(7) << s.min
        << L"   p95 " << std::setw(7) << s.p95 << L"   max " << std::setw(7) << s.max
        << L" ms   (" << s.count << L" probes)\n";
}

uint64_t sharedEpoch(std::initializer_list<const Recording*> recordings) {
    uint64_t epoch = UINT64_MAX;
    for (const auto* r : recordings) {
        for (const auto& p : r->packets) {
            if (p.stampValid) { epoch = std::min(epoch, p.qpc); break; }
        }
    }
    return epoch == UINT64_MAX ? 0 : epoch;
}

// ---- Self-test: synthetic recordings with a known delay, no audio device needed ----

Recording synthesize(const wchar_t* label, unsigned rate, double streamStart, double probeOffset, double seconds,
    uint64_t epoch, std::mt19937& rng, bool interference, bool dropPacket) {
    Recording r;
    r.label = label;
    r.rate = rate;
    std::normal_distribution<double> hiss(0.0, 0.001);
    std::uniform_real_distribution<double> stampJitter(-0.0003, 0.0003);
    const std::size_t total = static_cast<std::size_t>(seconds * rate);
    const std::size_t packetFrames = rate / 100;
    const uint64_t firstPosition = 4000;
    for (std::size_t begin = 0; begin + packetFrames <= total; begin += packetFrames) {
        const bool dropped = dropPacket && begin / packetFrames == 517;
        if (dropped) continue; // the device counter moves on, the samples never arrive
        Packet packet;
        packet.start = r.samples.size();
        packet.position = firstPosition + begin;
        packet.frames = static_cast<uint32_t>(packetFrames);
        packet.qpc = epoch + static_cast<uint64_t>(std::llround((streamStart + static_cast<double>(begin) / rate +
            stampJitter(rng)) * 1e7));
        for (std::size_t i = begin; i < begin + packetFrames; ++i) {
            const double time = streamStart + static_cast<double>(i) / rate;
            double value = hiss(rng);
            if (time >= probeOffset) value += 0.03 * probeValue(std::fmod(time - probeOffset, periodSeconds));
            if (interference) value += 0.03 * std::sin(tau * 440.0 * time);
            r.samples.push_back(static_cast<float>(value));
        }
        r.packets.push_back(packet);
    }
    return r;
}

bool selfTestCase(const wchar_t* name, unsigned rateA, unsigned rateB, double delayMs, bool interference, bool dropPacket) {
    std::mt19937 rng(20261221);
    const uint64_t epochBase = 5'000'000'000ULL;
    const double seconds = 8.0;
    const auto a = synthesize(L"reference", rateA, 0.2, 0.3371, seconds, epochBase, rng, false, false);
    const auto b = synthesize(L"delayed", rateB, 0.3234567, 0.3371 + delayMs / 1000.0, seconds, epochBase, rng,
        interference, dropPacket);
    const uint64_t epoch = sharedEpoch({&a, &b});
    auto from = locate(a, epoch);
    const auto to = locate(b, epoch);
    keepPeriodic(from, 0.006);
    const auto stats = summarize(pairDelays(from, to, 0.0));
    const double expectedProbes = std::floor((seconds - 0.4 - delayMs / 1000.0) / periodSeconds);
    const bool ok = stats.count + 2 >= expectedProbes && std::abs(stats.median - delayMs) < 0.05 &&
        stats.max - stats.min < 0.2;
    std::wcout << (ok ? L"[PASS] " : L"[FAIL] ") << name << L": expected " << std::fixed << std::setprecision(4)
        << delayMs << L" ms, measured median " << stats.median << L" ms, spread " << (stats.max - stats.min)
        << L" ms, " << stats.count << L" probes\n";
    return ok;
}

int selfTest() {
    bool ok = true;
    ok &= selfTestCase(L"same rate", 48000, 48000, 37.3125, false, false);
    ok &= selfTestCase(L"44.1 kHz destination with a 440 Hz tone", 48000, 44100, 61.7, true, false);
    ok &= selfTestCase(L"192 kHz destination", 48000, 192000, 12.34, false, false);
    ok &= selfTestCase(L"dropped packet on the destination", 48000, 48000, 45.0, false, true);
    std::wcout << (ok ? L"LATENCY SELF-TEST PASSED\n" : L"LATENCY SELF-TEST FAILED\n");
    return ok ? 0 : 1;
}

// ---- Devices ----

std::vector<DWORD> otherActiveSessions(IMMDevice* device) {
    std::vector<DWORD> pids;
    ComPtr<IAudioSessionManager2> manager;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
            reinterpret_cast<void**>(manager.GetAddressOf())))) return pids;
    ComPtr<IAudioSessionEnumerator> sessions;
    if (FAILED(manager->GetSessionEnumerator(&sessions))) return pids;
    int count = 0;
    sessions->GetCount(&count);
    for (int i = 0; i < count; ++i) {
        ComPtr<IAudioSessionControl> control;
        if (FAILED(sessions->GetSession(i, &control))) continue;
        AudioSessionState state = AudioSessionStateInactive;
        if (FAILED(control->GetState(&state)) || state != AudioSessionStateActive) continue;
        ComPtr<IAudioSessionControl2> extended;
        DWORD pid = 0;
        if (FAILED(control.As(&extended)) || FAILED(extended->GetProcessId(&pid))) continue;
        if (pid && pid != GetCurrentProcessId()) pids.push_back(pid);
    }
    return pids;
}

Endpoint resolveEndpoint(IMMDeviceEnumerator* enumerator, const std::wstring& text, EDataFlow flow) {
    const auto all = listEndpoints(enumerator, DEVICE_STATE_ACTIVE, flow);
    for (const auto& e : all) if (e.id == text) return e;
    const auto lower = [](std::wstring value) {
        for (auto& c : value) c = static_cast<wchar_t>(std::towlower(c));
        return value;
    };
    const std::wstring wanted = lower(text);
    std::vector<Endpoint> matches;
    for (const auto& e : all) {
        if (lower(e.name).find(wanted) != std::wstring::npos) matches.push_back(e);
    }
    if (matches.size() == 1) return matches.front();
    std::wcerr << (matches.empty() ? L"No " : L"More than one ") << (flow == eRender ? L"output" : L"input")
        << L" matches \"" << text << L"\". Run: patch-ribbon-latency devices\n";
    for (const auto& e : matches) std::wcerr << L"  " << e.name << L"\n";
    check(E_INVALIDARG, L"Select a measurement endpoint");
    return {};
}

int listDevices(IMMDeviceEnumerator* enumerator) {
    for (const auto flow : {eRender, eCapture}) {
        std::wcout << (flow == eRender ? L"Outputs\n" : L"Inputs\n");
        for (const auto& e : listEndpoints(enumerator, DEVICE_STATE_ACTIVE, flow)) {
            std::wcout << L"  " << e.name << L"  |  " << e.sampleRate << L" Hz, " << e.channels << L" ch";
            if (flow == eCapture) {
                const auto device = openEndpoint(enumerator, e.id);
                const auto pids = otherActiveSessions(device.Get());
                if (!pids.empty()) {
                    std::wcout << L"  |  being recorded by PID";
                    for (DWORD pid : pids) std::wcout << L" " << pid;
                }
            }
            std::wcout << L"\n      " << e.id << L"\n";
        }
    }
    return 0;
}

// ---- Measurement ----

Handle spawnDonor(const std::wstring& playId, double seconds, double levelDb, DWORD& pid) {
    wchar_t self[MAX_PATH]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring command = L"\"" + std::wstring(self) + L"\" donor \"" + playId + L"\" " +
        std::to_wstring(seconds) + L" " + std::to_wstring(levelDb);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
            &startup, &info)) {
        check(HRESULT_FROM_WIN32(GetLastError()), L"Start the probe player process");
    }
    CloseHandle(info.hThread);
    pid = info.dwProcessId;
    return Handle(info.hProcess);
}

Json routeTelemetry(RoutingEngine& engine, const std::string& id) {
    const auto state = engine.getFullStateJson();
    if (const auto* routes = state.find("routes"); routes && routes->isArray()) {
        for (const auto& r : routes->arr()) {
            const auto* rid = r.find("id");
            if (rid && rid->asString() == id) return r;
        }
    }
    return Json::object();
}

double number(const Json& object, const char* key) {
    const auto* v = object.find(key);
    return v ? v->asDouble() : 0.0;
}

bool waitForRoute(RoutingEngine& engine, const std::string& id) {
    const auto deadline = GetTickCount64() + 6000;
    while (GetTickCount64() < deadline) {
        std::wstring reason;
        if (engine.hasRouteError(id, reason)) {
            std::wcerr << L"Route failed: " << reason << L"\n";
            return false;
        }
        if (engine.isRouteRunning(id)) return true;
        Sleep(50);
    }
    std::wcerr << L"Timed out waiting for the route's streams to start.\n";
    return false;
}

void describeStream(const Recording& r, const Located& located) {
    std::wcout << L"  " << std::left << std::setw(30) << r.label << std::right << r.rate << L" Hz, "
        << located.times.size() << L" probes, timestamp jitter " << std::fixed << std::setprecision(3)
        << located.clock.jitterMs << L" ms" << (located.clock.devicePositions ? L"" : L", no device positions");
    if (r.discontinuities) std::wcout << L", " << r.discontinuities << L" capture gaps";
    std::wcout << L"\n";
}

int measure(IMMDeviceEnumerator* enumerator, bool deviceMode, const std::vector<std::wstring>& names, const Options& options) {
    const auto play = resolveEndpoint(enumerator, names[0], eRender);
    const auto source = deviceMode ? resolveEndpoint(enumerator, names[1], eCapture) : Endpoint{};
    const auto destination = resolveEndpoint(enumerator, names[deviceMode ? 2 : 1], eRender);
    if (play.id == destination.id) {
        std::wcerr << L"The play output and the destination must be different outputs.\n";
        return 2;
    }
    const auto playDevice = openEndpoint(enumerator, play.id);
    const auto destinationDevice = openEndpoint(enumerator, destination.id);
    ComPtr<IMMDevice> sourceDevice;
    if (deviceMode) {
        sourceDevice = openEndpoint(enumerator, source.id);
        const auto listeners = otherActiveSessions(sourceDevice.Get());
        if (!listeners.empty() && !options.force) {
            std::wcerr << L"Another app is recording from \"" << source.name << L"\" right now (PID";
            for (DWORD pid : listeners) std::wcerr << L" " << pid;
            std::wcerr << L"). The probe chirps would be heard there. Stop it, or add --force.\n";
            return 2;
        }
    }

    std::wcout << L"Patch Ribbon latency | " << (deviceMode ? L"device route" : L"app route")
        << (options.external ? L" held by the running app" : L"") << L"\n"
        << L"  Play         " << play.name << L"\n";
    if (deviceMode) std::wcout << L"  Source       " << source.name << L"\n";
    std::wcout << L"  Destination  " << destination.name << L"\n" << std::flush;

    Handle stopPlayer = makeEvent(true);
    std::thread player;
    std::wstring playerError;
    Handle donor;
    DWORD donorPid = 0;
    // Stops the probe on every way out of this function, including an audio error.
    struct PlayerGuard {
        HANDLE stop;
        std::thread& thread;
        Handle& child;
        ~PlayerGuard() {
            SetEvent(stop);
            if (thread.joinable()) thread.join();
            if (child) {
                TerminateProcess(child.get(), 0);
                WaitForSingleObject(child.get(), 2000);
            }
        }
    } playerGuard{stopPlayer.get(), player, donor};
    const double playSeconds = options.seconds + 8;
    const auto startLocalPlayer = [&] {
        player = std::thread([&] {
            try {
                const Apartment apartment;
                playProbes(playDevice.Get(), playSeconds, options.levelDb, stopPlayer.get());
            } catch (const AudioError& error) {
                playerError = describe(error);
            }
        });
    };
    if (deviceMode || options.external) startLocalPlayer();
    else donor = spawnDonor(play.id, playSeconds, options.levelDb, donorPid);
    Sleep(400); // the play stream must exist before its mix can be recorded

    Json telemetry = Json::object();
    Recording playRecording, sourceRecording, destinationRecording;
    bool routeReady = true;
    {
        std::unique_ptr<RoutingEngine> engine;
        std::string routeId;
        if (!options.external) {
            EngineOptions engineOptions;
            engineOptions.persistState = false; // never touch the desktop app's saved workspace
            engine = std::make_unique<RoutingEngine>(engineOptions);
            RouteConfig route;
            route.sourceKind = deviceMode ? SourceKind::CaptureDevice : SourceKind::App;
            route.sourcePid = donorPid;
            route.sourceEndpointId = source.id;
            route.sourceName = deviceMode ? source.name : L"patch-ribbon-latency";
            route.sourceExe = L"patch-ribbon-latency.exe";
            route.destEndpointId = destination.id;
            route.destName = destination.name;
            routeId = engine->addRoute(std::move(route));
            // Device routes start muted by the feedback guard. This loop is the test's own.
            Json unmute = Json::object();
            unmute["muted"] = false;
            engine->updateRoute(routeId, unmute);
            routeReady = waitForRoute(*engine, routeId);
        }
        if (routeReady) {
            Tap playTap(playDevice.Get(), true, L"Play output mix");
            std::unique_ptr<Tap> sourceTap;
            if (deviceMode) sourceTap = std::make_unique<Tap>(sourceDevice.Get(), false, L"Source input");
            Tap destinationTap(destinationDevice.Get(), true, L"Destination output mix");
            Sleep(static_cast<DWORD>(options.seconds * 1000.0));
            if (engine) telemetry = routeTelemetry(*engine, routeId);
            playTap.stop();
            if (sourceTap) sourceTap->stop();
            destinationTap.stop();
            playRecording = std::move(playTap.recording);
            if (sourceTap) sourceRecording = std::move(sourceTap->recording);
            destinationRecording = std::move(destinationTap.recording);
        }
        if (engine) engine->removeRoute(routeId);
    }
    SetEvent(stopPlayer.get());
    if (player.joinable()) player.join();
    if (donor) {
        TerminateProcess(donor.get(), 0);
        WaitForSingleObject(donor.get(), 2000);
        donor.reset();
    }
    if (!routeReady) return 1;
    for (const auto* r : {&playRecording, &sourceRecording, &destinationRecording}) {
        if (!r->error.empty()) { std::wcerr << r->label << L": " << r->error << L"\n"; return 1; }
    }
    if (!playerError.empty()) { std::wcerr << L"Probe player: " << playerError << L"\n"; return 1; }

    const uint64_t epoch = deviceMode ? sharedEpoch({&playRecording, &sourceRecording, &destinationRecording})
                                      : sharedEpoch({&playRecording, &destinationRecording});
    auto atPlay = locate(playRecording, epoch);
    keepPeriodic(atPlay, 0.006);
    const auto atDestination = locate(destinationRecording, epoch);
    const auto atSource = deviceMode ? locate(sourceRecording, epoch) : Located{};
    std::wcout << L"Streams\n";
    describeStream(playRecording, atPlay);
    if (deviceMode) describeStream(sourceRecording, atSource);
    describeStream(destinationRecording, atDestination);
    if (atPlay.times.empty()) {
        std::wcerr << L"The probe never appeared in the play output's mix. Is that output enabled?\n";
        return 1;
    }

    const double notBefore = atPlay.times.front() + options.warmup;
    std::size_t played = 0;
    for (double t : atPlay.times) played += t >= notBefore;
    const auto measured = pairDelays(atPlay, atDestination, notBefore);
    const auto total = summarize(measured);
    // A new route starts with extra buffered audio and trims it over the first
    // half minute. Report the movement so a short run is not read as settled.
    const double moved = measured.size() >= 4 ? measured.back() - measured.front() : 0.0;
    Json result = Json::object();
    result["movedMs"] = moved;
    result["mode"] = deviceMode ? "device" : "app";
    result["external"] = options.external;
    result["play"] = play.name;
    result["destination"] = destination.name;
    result["playRate"] = playRecording.rate;
    result["destinationRate"] = destinationRecording.rate;
    result["probesPlayed"] = static_cast<unsigned>(played);
    result["warmupSeconds"] = options.warmup;
    result["playJitterMs"] = atPlay.clock.jitterMs;
    result["destinationJitterMs"] = atDestination.clock.jitterMs;

    std::wcout << L"Delay after " << std::fixed << std::setprecision(1) << options.warmup << L" s warm-up, "
        << played << L" probes played\n";
    if (deviceMode) {
        const auto loop = summarize(pairDelays(atPlay, atSource, notBefore));
        const auto route = summarize(pairDelays(atSource, atDestination, notBefore));
        printStats(L"Play mix to destination mix", total);
        printStats(L"Play mix to source capture", loop);
        printStats(L"Route: source to destination", route);
        result["source"] = source.name;
        result["sourceRate"] = sourceRecording.rate;
        result["sourceJitterMs"] = atSource.clock.jitterMs;
        result["total"] = statsJson(total);
        result["loop"] = statsJson(loop);
        result["route"] = statsJson(route);
    } else {
        printStats(L"Route: play mix to destination", total);
        result["route"] = statsJson(total);
    }
    if (std::abs(moved) >= 1.0) {
        std::wcout << L"  The delay moved " << std::showpos << std::fixed << std::setprecision(2)
            << moved << std::noshowpos << L" ms during the measured part: the route was still adjusting its buffer."
            << L" A longer --warmup gives a steadier figure.\n";
    }
    if (options.verbose) {
        std::wcout << L"Per probe (ms):";
        for (double d : pairDelays(atPlay, atDestination, atPlay.times.front())) {
            std::wcout << L" " << std::fixed << std::setprecision(2) << d;
        }
        std::wcout << L"\n";
    }
    if (!options.external) {
        const auto* state = telemetry.find("state");
        std::wcout << L"Patch Ribbon reports " << std::fixed << std::setprecision(1) << number(telemetry, "latencyMs")
            << L" ms for this route (output buffer " << static_cast<unsigned>(number(telemetry, "bufferFrames"))
            << L" frames, ring fill " << static_cast<unsigned>(number(telemetry, "measuredFillFrames"))
            << L" frames, " << static_cast<unsigned>(number(telemetry, "underruns")) << L" underruns, "
            << static_cast<unsigned>(number(telemetry, "hardResets")) << L" resets, state "
            << toWide(state ? state->asString() : std::string("unknown")) << L")\n";
        result["reportedLatencyMs"] = number(telemetry, "latencyMs");
        result["bufferFrames"] = number(telemetry, "bufferFrames");
        result["ringFillFrames"] = number(telemetry, "measuredFillFrames");
        result["underruns"] = number(telemetry, "underruns");
        result["hardResets"] = number(telemetry, "hardResets");
    }
    const bool enough = played > 0 && total.count * 5 >= played * 4;
    result["ok"] = enough;
    std::wcout << toWide(result.dump()) << std::endl;
    if (!enough) {
        std::wcerr << L"Only " << total.count << L" of " << played
            << L" probes reached the destination. Check that the route is unmuted and the level is audible.\n";
    }
    return enough ? 0 : 1;
}

void usage() {
    std::wcout << L"Patch Ribbon latency test\n"
        << L"  patch-ribbon-latency devices\n"
        << L"  patch-ribbon-latency selftest\n"
        << L"  patch-ribbon-latency app \"<play output>\" \"<destination output>\" [options]\n"
        << L"  patch-ribbon-latency device \"<play output>\" \"<source input>\" \"<destination output>\" [options]\n"
        << L"An endpoint is its full ID or any unique part of its name.\n"
        << L"Options: --seconds N (12)  --level dB (-30)  --warmup S (2)  --external  --force  --verbose\n";
}
} // namespace

int wmain(int argc, wchar_t* argv[]) {
    _setmode(_fileno(stdout), _O_U8TEXT);
    _setmode(_fileno(stderr), _O_U8TEXT);
    try {
        if (argc < 2) { usage(); return 2; }
        const std::wstring_view command(argv[1]);
        if (command == L"selftest") return selfTest();
        const Apartment apartment;
        const auto enumerator = makeEnumerator();
        if (command == L"devices") return listDevices(enumerator.Get());
        if (command == L"donor" && argc == 5) {
            const auto device = openEndpoint(enumerator.Get(), argv[2]);
            Handle never = makeEvent(true);
            playProbes(device.Get(), std::wcstod(argv[3], nullptr), std::wcstod(argv[4], nullptr), never.get());
            return 0;
        }
        const bool deviceMode = command == L"device";
        if (!deviceMode && command != L"app") { usage(); return 2; }
        Options options;
        std::vector<std::wstring> names;
        for (int i = 2; i < argc; ++i) {
            const std::wstring_view arg(argv[i]);
            const bool hasValue = i + 1 < argc;
            if (arg == L"--seconds" && hasValue) options.seconds = std::wcstod(argv[++i], nullptr);
            else if (arg == L"--level" && hasValue) options.levelDb = std::wcstod(argv[++i], nullptr);
            else if (arg == L"--warmup" && hasValue) options.warmup = std::wcstod(argv[++i], nullptr);
            else if (arg == L"--external") options.external = true;
            else if (arg == L"--force") options.force = true;
            else if (arg == L"--verbose") options.verbose = true;
            else if (arg.starts_with(L"--")) { usage(); return 2; }
            else names.emplace_back(arg);
        }
        if (names.size() != (deviceMode ? 3u : 2u)) { usage(); return 2; }
        options.seconds = std::clamp(options.seconds, 4.0, 600.0);
        options.levelDb = std::clamp(options.levelDb, -60.0, -6.0);
        options.warmup = std::clamp(options.warmup, 0.0, options.seconds - 2.0);
        return measure(enumerator.Get(), deviceMode, names, options);
    } catch (const AudioError& error) {
        std::wcerr << describe(error) << L'\n';
        return 1;
    }
}
