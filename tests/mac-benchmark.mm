// Build this translation unit instead of AudioGraph.mm to exercise the
// private HAL callbacks with synthetic buffers and no microphone or output.
#import "../macos/AudioGraph.mm"
#import "../macos/RouteState.h"
#include <chrono>

using Clock = std::chrono::steady_clock;

static void run(unsigned sourceRate, bool mute) {
    constexpr unsigned frames = 256;
    auto feed = std::make_shared<Feed>();
    feed->resampler.configure(sourceRate, 48000, 1536);
    feed->antiAlias.configure(sourceRate, 48000);
    feed->targetGain.store(1);
    IO src, dest;
    src.publish({feed});
    dest.publish({feed});
    dest.rate = 48000;
    dest.channels = 2;
    dest.safeMute = std::make_shared<std::atomic<bool>>(mute);
    dest.outputChannels.resize(2);
    std::vector<float> input(frames * 2 * (sourceRate / dest.rate)), output(frames * 2);
    for (unsigned i = 0; i < input.size(); ++i) input[i] = float(0.25 * std::sin(i * 0.19));
    AudioBufferList in{1, {{2, UInt32(input.size() * sizeof(float)), input.data()}}};
    AudioBufferList out{1, {{2, UInt32(output.size() * sizeof(float)), output.data()}}};
    double check = 0;
    for (int i = 0; i < 6; ++i) {
        auto start = Clock::now();
        for (int block = 0; block < 8000; ++block) {
            capture(0, nullptr, &in, nullptr, nullptr, nullptr, &src);
            render(0, nullptr, nullptr, nullptr, &out, nullptr, &dest);
            check += std::abs(output[block % output.size()]);
        }
        if (i) printf("%.3f ", std::chrono::duration<double, std::nano>(Clock::now()-start).count() / (8000*frames));
    }
    if ((check == 0) != mute || feed->overruns || feed->underruns || feed->resets) std::abort();
    printf("ns/frame %u -> 48000 muted=%d check=%.5f\n",sourceRate, mute, check);
}

int main() {
    printf("Inline bytes: feed=%zu resampler=%zu\n", sizeof(Feed), sizeof(AdaptiveResampler));
    @autoreleasepool {
        PRRouteState *state = [[PRRouteState alloc] initWithStateURL:nil asynchronousGraph:NO];
        for (int i = 0; i < 6; ++i) {
            auto start = Clock::now();
            for (int n = 0; n < 30; ++n) @autoreleasepool {
                [state refreshInventory];
                (void)[state snapshot];
            }
            if (i) printf("%.3f ", std::chrono::duration<double, std::milli>(Clock::now()-start).count()/30);
        }
        puts("ms/inventory refresh + snapshot");
        run(48000, false);
        run(48000, true);
        run(96000, false);
    }
}
