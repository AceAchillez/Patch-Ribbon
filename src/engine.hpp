#pragma once

#include "json.hpp"
#include "wasapi.hpp"

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace patch_ribbon {

enum class SourceKind { App, CaptureDevice };

enum class RouteState {
    Idle,
    Running,
    Muted,
    WaitingForOutput,
    WaitingForApp,
    Error
};

struct RouteConfig {
    std::string id;
    SourceKind sourceKind = SourceKind::App;
    DWORD sourcePid = 0;
    std::wstring sourceExe;
    std::wstring sourceName;
    std::wstring sourceEndpointId; // Used for CaptureDevice
    std::wstring destEndpointId;
    std::wstring destName;
    float gainDb = 0.0f;
    bool muted = false;
    bool solo = false;
    bool swapLR = false;
    bool mono = false;
    bool enabled = true;
    unsigned destChL = 0;
    unsigned destChR = 1;
};

struct SnapshotSlot {
    int slot = 0; // 1..6
    std::string name;
    bool populated = false;
    std::vector<RouteConfig> routes;
};

class RoutingEngine {
public:
    RoutingEngine();
    ~RoutingEngine();
    RoutingEngine(const RoutingEngine&) = delete;
    RoutingEngine& operator=(const RoutingEngine&) = delete;

    // Mutations (thread-safe, callable from UI thread)
    std::string addRoute(RouteConfig config);
    bool removeRoute(const std::string& id);
    bool updateRoute(const std::string& id, const Json& patch);
    void clearAllRoutes();
    void setPanicMute(bool muted);
    bool isPanicMuted() const { return panicMute.load(std::memory_order_relaxed); }
    void clearClips();
    bool setOriginalAppMute(const std::string& routeId, bool mute);

    // Snapshots
    void saveSnapshot(int slot, const std::string& name);
    bool recallSnapshot(int slot);
    void clearSnapshot(int slot);

    // State & telemetry serialization for WebView2 bridge
    Json getFullStateJson();
    Json getMetersJson();

    // Persistence
    void saveStateToDisk();
    void loadStateFromDisk();

    // Icon cache helper (exePath -> data:image/png;base64,...)
    std::string getAppIconDataUrl(const std::wstring& exePath);

private:
    struct RouteFeed;
    struct SourceNode;
    struct DestNode;

    void controlLoop();
    void refreshInventoryLocked();
    void rebuildGraphLocked();
    void notifyTopologyChanged();
    std::wstring stateFilePath() const;
    static const char* stateToString(RouteState s);

    mutable std::mutex mutex;
    Handle stopControlEvent;
    Handle wakeControlEvent;
    std::thread controlThread;

    std::atomic<bool> panicMute{false};
    std::atomic<bool> anySolo{false};
    std::atomic<uint64_t> nextRouteSeq{1};

    // Cached live inventory
    std::vector<Session> cachedSessions;
    std::vector<Endpoint> cachedOutputs;
    std::vector<Endpoint> cachedInputs;

    // Active routes & graph nodes
    struct RouteEntry {
        RouteConfig config;
        std::shared_ptr<RouteFeed> feed;
        bool doubleMonitoringSameEndpoint = false;
        bool originalActive = false;
        bool originalMuted = false;
        std::wstring originalEndpointId;
        std::wstring originalEndpointName;
    };
    std::vector<RouteEntry> routes;
    std::unordered_map<std::string, std::shared_ptr<SourceNode>> sourceNodes;
    std::unordered_map<std::wstring, std::shared_ptr<DestNode>> destNodes;
    std::vector<SnapshotSlot> snapshots;

    // Icon cache (exePath -> base64 data url)
    std::mutex iconMutex;
    std::unordered_map<std::wstring, std::string> iconCache;
};

}
