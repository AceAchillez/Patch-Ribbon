#pragma once

#include "json.hpp"
#include "wasapi.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace patch_ribbon {

enum CableCliExitCode : DWORD {
    kCableExitOk = 0,
    kCableExitUsage = 1,
    kCableExitNotAdmin = 2,
    kCableExitMissingFiles = 3,
    kCableExitSignatureBlocked = 4,
    kCableExitStageFailed = 5,
    kCableExitBindFailed = 6
};

struct DriverPackageInfo {
    bool directoryFound = false;
    bool infPresent = false;
    bool sysPresent = false;
    bool catPresent = false;
    std::filesystem::path dirPath;
    std::filesystem::path infPath;
    std::filesystem::path sysPath;
    std::filesystem::path catPath;
    std::string signingStatus = "not_bundled"; // "signed_whql", "signed_dev", "unsigned_source_only", "not_bundled"
    std::wstring signerSubject;
    std::wstring signerIssuer;
    bool trustVerified = false;
    bool microsoftSigned = false;
    bool signatureTampered = false;
    std::string version = "0.5.0";
};

struct PnpCableDevice {
    std::wstring instanceId;
    std::wstring friendlyName;
    std::wstring manufacturer;
    std::vector<std::wstring> hardwareIds;
    bool isPatchRibbon = false;
    bool started = false;
    bool hasProblem = false;
    ULONG problemCode = 0;
};

class CableManager {
public:
    using CompletionCallback = std::function<void()>;

    explicit CableManager(CompletionCallback onAsyncComplete = {});
    ~CableManager();
    CableManager(const CableManager&) = delete;
    CableManager& operator=(const CableManager&) = delete;

    Json statusJson(const std::vector<Endpoint>& outputs, const std::vector<Endpoint>& inputs);

    bool installBundledDriver(HWND parentHwnd, bool allowTestSigned, std::wstring& outError);
    bool uninstallDriver(HWND parentHwnd, std::wstring& outError);
    void configureAddon(int requestedCables, int requestedChannels, std::wstring& outMessage);

    bool isBusy() const { return busyFlag.load(std::memory_order_acquire); }
    std::wstring lastError() const;

    // Pure static helpers usable by CLI, RoutingEngine, and unit tests
    static bool isSamePatchRibbonCablePair(std::wstring_view srcName, std::wstring_view dstName);
    static std::wstring extractPatchRibbonCableDesignator(std::wstring_view name);
    static std::filesystem::path executableDirectory();
    static std::filesystem::path findBundledDriverDirectory();
    static std::filesystem::path findCliHelperExecutable();
    static DriverPackageInfo inspectDriverDirectory(const std::filesystem::path& dir);
    static DriverPackageInfo inspectBundledDriver();
    static bool isWindowsTestSigningEnabled();
    static std::vector<PnpCableDevice> enumerateVirtualCablePnpDevices();
    static std::string describePnpProblem(ULONG problemCode);

private:
    void launchElevatedCliAsync(HWND parentHwnd, const std::filesystem::path& cliExe,
        std::wstring parameters, bool isInstall);

    mutable std::mutex mutex;
    Handle stopEvent;
    std::thread worker;
    std::atomic<bool> busyFlag{false};
    std::wstring lastErrorText;
    std::wstring configNoteText;
    int preferredCableCount = 2;
    CompletionCallback onComplete;
};

} // namespace patch_ribbon
