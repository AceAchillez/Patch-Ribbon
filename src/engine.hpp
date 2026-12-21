#pragma once

#include "dsp.hpp"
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

enum class SourceKind { App, CaptureDevice, SystemAudio };

enum class InputChannelMode { StereoPair = 0, MonoLeft = 1, MonoRight = 2 };

enum class RouteState {
    Idle,
    Running,
    NoSignal,
    Muted,
    SoloSuppressed,
    WaitingForOutput,
    WaitingForApp,
    ChannelUnavailable,
    Retrying,
    Error
};

struct RouteConfig {
    std::string id;
    SourceKind sourceKind = SourceKind::App;
    DWORD sourcePid = 0;
    std::wstring sourceExe;
    std::wstring sourceIdentityKey;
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
    unsigned srcChL = 0;
    unsigned srcChR = 1;
    InputChannelMode inputMode = InputChannelMode::StereoPair;
    unsigned destChL = 0;
    unsigned destChR = 1;
    bool autoMutedForSafety = false;
};

struct SnapshotSlot {
    int slot = 0; // 1..6
    std::string name;
    bool populated = false;
    std::vector<RouteConfig> routes;
};

struct EngineOptions {
    bool persistState = true;
    std::wstring statePathOverride; // Optional isolated path for unit tests
};

class RoutingEngine {
public:
    explicit RoutingEngine(EngineOptions options = {});
    ~RoutingEngine();
    RoutingEngine(const RoutingEngine&) = delete;
    RoutingEngine& operator=(const RoutingEngine&) = delete;

    // Mutations (thread-safe, callable from UI or CLI)
    std::string addRoute(RouteConfig config);
    bool removeRoute(const std::string& id);
    bool updateRoute(const std::string& id, const Json& patch);
    void clearAllRoutes();
    bool undo();
    void setPanicMute(bool muted);
    bool isPanicMuted() const { return panicMute.load(std::memory_order_relaxed); }
    void clearClips();
    void setRestoreOnLaunch(bool enabled);
    bool getRestoreOnLaunch() const { return restoreOnLaunch.load(std::memory_order_relaxed); }
    bool unmuteAppInWindows(const std::string& routeId);

    // Snapshots
    void saveSnapshot(int slot, const std::string& name);
    bool recallSnapshot(int slot);
    void clearSnapshot(int slot);

    // State and telemetry snapshots for UI and CLI clients
    Json getFullStateJson();
    Json getMetersJson();
    void setWindowVisible(bool visible);
    void requestDeviceRefresh();
    uint64_t getCachedEndpoints(std::vector<Endpoint>& outputs, std::vector<Endpoint>& inputs) const;

    // Readiness query (for console/verification harness)
    bool isRouteRunning(const std::string& id) const;
    bool hasRouteError(const std::string& id, std::wstring& outReason) const;

    // Persistence (atomic LocalAppData with .bak fallback)
    void flushStateNow();
    void loadStateFromDisk();

    // Exposed for unit tests
    static uint64_t parseNumericRouteId(const std::string& id);
    static bool isDirectCableLoop(std::wstring_view srcName, std::wstring_view dstName);
    static bool isFeedbackOrLoopRisk(SourceKind kind, std::wstring_view srcName, std::wstring_view dstName);

private:
    struct RouteFeed;
    struct FeedList;
    struct SourceNode;
    struct DestNode;

    struct UndoFrame {
        std::string label;
        std::vector<RouteConfig> routes;
        int activeSceneSlot = 0;
    };

    struct RouteEntry {
        RouteConfig config;
        std::shared_ptr<RouteFeed> feed;
        bool doubleMonitoringSameEndpoint = false;
        bool originalActive = false;
        bool originalMuted = false;
        std::wstring originalEndpointId;
        std::wstring originalEndpointName;
    };

    struct GroupedApp {
        DWORD rootPid = 0;
        std::vector<DWORD> pids;
        std::wstring exe;
        std::wstring exePath;
        std::wstring identityKey;
        std::wstring name;
        std::wstring endpoint;
        std::wstring endpointId;
        bool active = false;
        bool muted = false;
        float peak = 0.0f;
        unsigned streamCount = 0;
    };

    // A removed route's feed, kept published until its fade-out has played.
    struct FadingFeed {
        RouteConfig config;
        std::shared_ptr<RouteFeed> feed;
        ULONGLONG deadline = 0;
    };

    void controlLoop();
    void rebuildGraphLocked(std::vector<std::shared_ptr<SourceNode>>& retireSrc,
        std::vector<std::shared_ptr<DestNode>>& retireDst);
    void beginFadeLocked(const RouteConfig& publishedAs, const std::shared_ptr<RouteFeed>& feed);
    void deferRetire(std::vector<std::shared_ptr<SourceNode>>& retireSrc,
        std::vector<std::shared_ptr<DestNode>>& retireDst);
    void pushUndoLocked(std::string label);
    void markStateDirtyLocked();
    Json buildStateDocLocked() const;
    void saveStateIfDirty();
    void writeStateSnapshot(const Json& doc);
    void advanceIdFloorLocked(const std::vector<RouteConfig>& list);
    void notifyTopologyChanged();
    std::wstring stateFilePath() const;
    static const char* stateToString(RouteState s);
    static const char* inputModeToString(InputChannelMode m);
    static InputChannelMode inputModeFromString(const std::string& s);

    EngineOptions options;
    mutable std::mutex mutex;
    // Serializes state-file writers. Taken before `mutex`, never while holding it.
    std::mutex saveMutex;
    Handle stopControlEvent;
    Handle wakeControlEvent;
    std::thread controlThread;
    std::atomic<bool> controlAlive{false};

    std::atomic<bool> panicMute{false};
    std::atomic<bool> restoreOnLaunch{true};
    std::atomic<uint64_t> nextRouteSeq{1};
    std::atomic<uint64_t> graphRevision{1};
    std::atomic<uint64_t> deviceEventGen{0};
    std::atomic<bool> windowVisible{true};

    // Debounced persistence state (guarded by mutex)
    bool stateDirty = false;
    ULONGLONG stateDirtySince = 0;
    std::wstring lastSaveError;
    int activeSceneSlot = 0;
    bool sceneModified = false;

    // Cached live inventory
    std::vector<Session> cachedSessions;
    std::vector<GroupedApp> cachedApps;
    std::vector<Endpoint> cachedOutputs;
    std::vector<Endpoint> cachedInputs;

    // Active routes, undo stack, snapshots & graph nodes
    std::vector<RouteEntry> routes;
    std::vector<UndoFrame> undoStack;
    std::unordered_map<std::string, std::shared_ptr<SourceNode>> sourceNodes;
    std::unordered_map<std::wstring, std::shared_ptr<DestNode>> destNodes;
    std::vector<SnapshotSlot> snapshots;

    // Handed to the control thread so the caller never waits for a fade or a thread join
    std::vector<FadingFeed> fadingFeeds;
    std::vector<std::shared_ptr<SourceNode>> pendingRetireSrc;
    std::vector<std::shared_ptr<DestNode>> pendingRetireDst;
};

} // namespace patch_ribbon
