#include "cable_manager.hpp"
#include "wasapi.hpp"

#include <windows.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <setupapi.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace {
using namespace patch_ribbon;

constexpr const wchar_t* kPatchRibbonHardwareId = L"ROOT\\PatchRibbonCable";
constexpr DWORD kInstallFlagForce = 0x00000001;

using UpdateDriverForPlugAndPlayDevicesWFn = BOOL(WINAPI*)(
    HWND hwndParent, LPCWSTR hardwareId, LPCWSTR fullInfPath, DWORD installFlags, PBOOL rebootRequired);
using DiInstallDriverWFn = BOOL(WINAPI*)(
    HWND hwndParent, LPCWSTR fullInfPath, DWORD flags, PBOOL needReboot);

struct ModuleGuard {
    HMODULE handle = nullptr;
    explicit ModuleGuard(HMODULE h) : handle(h) {}
    ~ModuleGuard() { if (handle) FreeLibrary(handle); }
    ModuleGuard(const ModuleGuard&) = delete;
    ModuleGuard& operator=(const ModuleGuard&) = delete;
};

struct DevInfoGuard {
    HDEVINFO handle = INVALID_HANDLE_VALUE;
    explicit DevInfoGuard(HDEVINFO h) : handle(h) {}
    ~DevInfoGuard() {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr) {
            SetupDiDestroyDeviceInfoList(handle);
        }
    }
    DevInfoGuard(const DevInfoGuard&) = delete;
    DevInfoGuard& operator=(const DevInfoGuard&) = delete;
};

std::wstring toLowerW(std::wstring_view s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

bool isProcessElevated() {
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &rawToken)) return false;
    Handle token(rawToken);
    TOKEN_ELEVATION elevation{};
    DWORD retLen = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof(elevation), &retLen)) {
        return false;
    }
    return elevation.TokenIsElevated != 0;
}

std::vector<std::wstring> readHardwareIds(HDEVINFO set, SP_DEVINFO_DATA& data) {
    DWORD regType = 0;
    DWORD needed = 0;
    SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_HARDWAREID, &regType, nullptr, 0, &needed);
    if (needed < sizeof(wchar_t)) return {};
    std::vector<BYTE> buf(needed + 2 * sizeof(wchar_t), 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_HARDWAREID, &regType,
            buf.data(), static_cast<DWORD>(buf.size()), nullptr)) {
        return {};
    }
    std::vector<std::wstring> ids;
    const auto* cur = reinterpret_cast<const wchar_t*>(buf.data());
    const std::size_t maxChars = buf.size() / sizeof(wchar_t);
    std::size_t pos = 0;
    while (pos < maxChars && cur[pos] != L'\0') {
        std::wstring s(cur + pos);
        pos += s.size() + 1;
        if (!s.empty()) ids.push_back(std::move(s));
    }
    return ids;
}

bool matchesPatchRibbonHwId(HDEVINFO set, SP_DEVINFO_DATA& data) {
    for (const auto& id : readHardwareIds(set, data)) {
        if (toLowerW(id) == L"root\\patchribboncable") return true;
    }
    return false;
}

std::wstring queryDevNodeOemInf(HDEVINFO set, SP_DEVINFO_DATA& data) {
    HKEY hKey = SetupDiOpenDevRegKey(set, &data, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ);
    if (hKey == INVALID_HANDLE_VALUE || !hKey) return {};
    wchar_t infBuf[MAX_PATH]{};
    DWORD bytes = sizeof(infBuf);
    DWORD type = 0;
    std::wstring result;
    if (RegQueryValueExW(hKey, L"InfPath", nullptr, &type, reinterpret_cast<LPBYTE>(infBuf), &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        result = infBuf;
    }
    RegCloseKey(hKey);
    return result;
}

unsigned countExistingPatchRibbonNodes(bool presentOnly) {
    const DWORD flags = presentOnly ? (DIGCF_ALLCLASSES | DIGCF_PRESENT) : DIGCF_ALLCLASSES;
    DevInfoGuard set(SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, flags));
    if (set.handle == INVALID_HANDLE_VALUE || !set.handle) return 0;
    unsigned count = 0;
    for (DWORD i = 0; ; ++i) {
        SP_DEVINFO_DATA data{};
        data.cbSize = sizeof(data);
        if (!SetupDiEnumDeviceInfo(set.handle, i, &data)) break;
        if (matchesPatchRibbonHwId(set.handle, data)) ++count;
    }
    return count;
}

bool createRootDevNode(const std::filesystem::path& infPath, std::wstring& outInstanceId, DWORD& outErr) {
    GUID classGuid = GUID_DEVCLASS_MEDIA;
    wchar_t className[MAX_CLASS_NAME_LEN] = L"MEDIA";
    if (!SetupDiGetINFClassW(infPath.c_str(), &classGuid, className, ARRAYSIZE(className), nullptr)) {
        classGuid = GUID_DEVCLASS_MEDIA;
        wcscpy_s(className, L"MEDIA");
    }

    DevInfoGuard set(SetupDiCreateDeviceInfoList(&classGuid, nullptr));
    if (set.handle == INVALID_HANDLE_VALUE || !set.handle) {
        outErr = GetLastError();
        return false;
    }

    SP_DEVINFO_DATA data{};
    data.cbSize = sizeof(data);
    if (!SetupDiCreateDeviceInfoW(set.handle, className, &classGuid,
            L"Patch Ribbon Virtual Audio Cable", nullptr, DICD_GENERATE_ID, &data)) {
        outErr = GetLastError();
        return false;
    }

    // Double-null-terminated REG_MULTI_SZ hardware ID
    std::vector<wchar_t> multiSz;
    const std::wstring hw(kPatchRibbonHardwareId);
    multiSz.insert(multiSz.end(), hw.begin(), hw.end());
    multiSz.push_back(L'\0');
    multiSz.push_back(L'\0');

    if (!SetupDiSetDeviceRegistryPropertyW(set.handle, &data, SPDRP_HARDWAREID,
            reinterpret_cast<const BYTE*>(multiSz.data()),
            static_cast<DWORD>(multiSz.size() * sizeof(wchar_t)))) {
        outErr = GetLastError();
        return false;
    }

    if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set.handle, &data)) {
        outErr = GetLastError();
        return false;
    }

    wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
    if (SetupDiGetDeviceInstanceIdW(set.handle, &data, instBuf, ARRAYSIZE(instBuf), nullptr)) {
        outInstanceId = instBuf;
    }
    outErr = ERROR_SUCCESS;
    return true;
}

void removeSpecificDevNode(const std::wstring& instanceId) {
    if (instanceId.empty()) return;
    DevInfoGuard set(SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES));
    if (set.handle == INVALID_HANDLE_VALUE || !set.handle) return;
    for (DWORD i = 0; ; ++i) {
        SP_DEVINFO_DATA data{};
        data.cbSize = sizeof(data);
        if (!SetupDiEnumDeviceInfo(set.handle, i, &data)) break;
        wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
        if (SetupDiGetDeviceInstanceIdW(set.handle, &data, instBuf, ARRAYSIZE(instBuf), nullptr) &&
            toLowerW(instBuf) == toLowerW(instanceId)) {
            SetupDiCallClassInstaller(DIF_REMOVE, set.handle, &data);
            break;
        }
    }
}

void usage() {
    std::cout << "Patch Ribbon Virtual Audio Cable Helper (Windows)\n"
              << "Usage:\n"
              << "  patch-ribbon-cable status [--json]\n"
              << "  patch-ribbon-cable verify <driverDir> [--json]\n"
              << "  patch-ribbon-cable install <driverDir> [--allow-test-signed]\n"
              << "  patch-ribbon-cable uninstall\n";
}

int cmdStatus(bool asJson) {
    std::vector<Endpoint> outputs;
    std::vector<Endpoint> inputs;
    try {
        const Apartment apartment;
        auto enumerator = makeEnumerator();
        outputs = listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE, eRender);
        inputs = listEndpoints(enumerator.Get(), DEVICE_STATE_ACTIVE, eCapture);
    } catch (...) {
    }

    CableManager manager;
    const Json st = manager.statusJson(outputs, inputs);
    if (asJson) {
        std::cout << st.dump() << "\n";
        return kCableExitOk;
    }

    std::cout << "Patch Ribbon Virtual Audio Cable Status\n"
              << "  Installed:        " << (st.find("installed")->asBool() ? "yes" : "no") << "\n"
              << "  Active:           " << (st.find("active")->asBool() ? "yes" : "no") << "\n"
              << "  Bundled package:  " << (st.find("bundledAvailable")->asBool() ? "yes" : "no") << "\n"
              << "  Signing status:   " << st.find("signingStatus")->asString() << "\n"
              << "  Test signing OS:  " << (CableManager::isWindowsTestSigningEnabled() ? "enabled" : "disabled") << "\n"
              << "  Status:           " << st.find("statusText")->asString() << "\n"
              << "  Hint:             " << st.find("actionHint")->asString() << "\n";

    if (const auto* pr = st.find("patchRibbonCables"); pr && pr->isArray() && !pr->arr().empty()) {
        std::cout << "\nPatch Ribbon Cables:\n";
        for (const auto& c : pr->arr()) {
            std::cout << "  - " << c.find("name")->asString()
                      << " [" << c.find("channels")->asUint() << " ch, "
                      << c.find("sampleRate")->asUint() << " Hz, "
                      << c.find("bitDepth")->asUint() << "-bit] "
                      << (c.find("online")->asBool() ? "(online)" : "(incomplete)") << "\n";
        }
    }

    if (const auto* tp = st.find("thirdPartyCables"); tp && tp->isArray() && !tp->arr().empty()) {
        std::cout << "\nDetected Third-Party Virtual Cables:\n";
        for (const auto& c : tp->arr()) {
            std::cout << "  - " << c.find("name")->asString()
                      << " [" << c.find("channels")->asUint() << " ch, "
                      << c.find("sampleRate")->asUint() << " Hz, "
                      << c.find("bitDepth")->asUint() << "-bit] "
                      << (c.find("healthy")->asBool() ? "(healthy)" : "(degraded)");
            const std::string warn = c.find("warning")->asString();
            if (!warn.empty()) std::cout << " - Warning: " << warn;
            std::cout << "\n";
        }
    }
    return kCableExitOk;
}

int cmdVerify(const std::filesystem::path& dir, bool asJson) {
    const DriverPackageInfo pkg = CableManager::inspectDriverDirectory(dir);
    const bool testSignOs = CableManager::isWindowsTestSigningEnabled();

    if (asJson) {
        Json j = Json::object();
        j["directory"] = pkg.dirPath.wstring();
        j["directoryFound"] = pkg.directoryFound;
        j["infPresent"] = pkg.infPresent;
        j["sysPresent"] = pkg.sysPresent;
        j["catPresent"] = pkg.catPresent;
        j["signingStatus"] = pkg.signingStatus;
        j["signerSubject"] = pkg.signerSubject;
        j["signerIssuer"] = pkg.signerIssuer;
        j["trustVerified"] = pkg.trustVerified;
        j["microsoftSigned"] = pkg.microsoftSigned;
        j["signatureTampered"] = pkg.signatureTampered;
        j["windowsTestSigningEnabled"] = testSignOs;
        j["version"] = pkg.version;
        std::cout << j.dump() << "\n";
    } else {
        std::cout << "Driver Package Verification: " << toUtf8(dir.wstring()) << "\n"
                  << "  INF present:       " << (pkg.infPresent ? "yes" : "no") << "\n"
                  << "  SYS present:       " << (pkg.sysPresent ? "yes" : "no") << "\n"
                  << "  CAT present:       " << (pkg.catPresent ? "yes" : "no") << "\n"
                  << "  Version:           " << pkg.version << "\n"
                  << "  Signing status:    " << pkg.signingStatus << "\n"
                  << "  Signer subject:    " << (pkg.signerSubject.empty() ? "(none)" : toUtf8(pkg.signerSubject)) << "\n"
                  << "  Signer issuer:     " << (pkg.signerIssuer.empty() ? "(none)" : toUtf8(pkg.signerIssuer)) << "\n"
                  << "  WinVerifyTrust:    " << (pkg.trustVerified ? "trusted" : "untrusted/unsigned") << "\n"
                  << "  Microsoft WHQL:    " << (pkg.microsoftSigned ? "yes" : "no") << "\n"
                  << "  OS Test Signing:   " << (testSignOs ? "enabled" : "disabled") << "\n";
    }

    if (!pkg.infPresent || !pkg.sysPresent) return kCableExitMissingFiles;
    if (pkg.signatureTampered || !pkg.microsoftSigned) return kCableExitSignatureBlocked;
    return kCableExitOk;
}

int cmdInstall(const std::filesystem::path& dir, bool allowTestSigned) {
    if (!isProcessElevated()) {
        std::cerr << "Error: Administrator privileges are required to install Patch Ribbon Virtual Audio Cable.\n";
        return kCableExitNotAdmin;
    }

    const DriverPackageInfo pkg = CableManager::inspectDriverDirectory(dir);
    if (!pkg.infPresent || !pkg.sysPresent) {
        std::cerr << "Error: Driver package is incomplete (PatchRibbonCable.inf and PatchRibbonCable.sys are required).\n";
        return kCableExitMissingFiles;
    }
    if (pkg.signatureTampered) {
        std::cerr << "Error: Driver binary failed Authenticode digest check.\n";
        return kCableExitSignatureBlocked;
    }

    const bool whqlOk = (pkg.signingStatus == "signed_whql");
    const bool testOk = (pkg.signingStatus == "signed_dev") && allowTestSigned &&
        CableManager::isWindowsTestSigningEnabled();
    if (!whqlOk && !testOk) {
        std::cerr << "Error: Windows 11 Secure Boot / Driver Signature Enforcement requires a Microsoft "
                  << "WHQL/Attestation-signed driver package (current status: " << pkg.signingStatus << ").\n";
        return kCableExitSignatureBlocked;
    }

    ModuleGuard newdev(LoadLibraryExW(L"newdev.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
    if (!newdev.handle) {
        std::cerr << "Error: Could not load Windows newdev.dll (error " << GetLastError() << ").\n";
        return kCableExitStageFailed;
    }
    const auto updateDriverFn = reinterpret_cast<UpdateDriverForPlugAndPlayDevicesWFn>(
        GetProcAddress(newdev.handle, "UpdateDriverForPlugAndPlayDevicesW"));
    const auto diInstallFn = reinterpret_cast<DiInstallDriverWFn>(
        GetProcAddress(newdev.handle, "DiInstallDriverW"));
    if (!updateDriverFn) {
        std::cerr << "Error: UpdateDriverForPlugAndPlayDevicesW unavailable in newdev.dll.\n";
        return kCableExitStageFailed;
    }

    // Stage INF into Windows Driver Store
    wchar_t oemInfPath[MAX_PATH]{};
    if (!SetupCopyOEMInfW(pkg.infPath.c_str(), pkg.dirPath.c_str(), SPOST_PATH, 0,
            oemInfPath, ARRAYSIZE(oemInfPath), nullptr, nullptr)) {
        BOOL stageReboot = FALSE;
        if (!diInstallFn || !diInstallFn(nullptr, pkg.infPath.c_str(), 0, &stageReboot)) {
            std::cerr << "Error: Failed staging driver package in Windows Driver Store (Win32 error "
                      << GetLastError() << ").\n";
            return kCableExitStageFailed;
        }
    }

    // Idempotent ROOT\PatchRibbonCable devnode creation (never creates duplicate nodes!)
    std::wstring createdInstanceId;
    if (countExistingPatchRibbonNodes(true) == 0) {
        DWORD createErr = 0;
        if (!createRootDevNode(pkg.infPath, createdInstanceId, createErr)) {
            std::cerr << "Error: Failed creating ROOT\\PatchRibbonCable device node (Win32 error "
                      << createErr << ").\n";
            return kCableExitBindFailed;
        }
    }

    BOOL rebootRequired = FALSE;
    if (!updateDriverFn(nullptr, kPatchRibbonHardwareId, pkg.infPath.c_str(),
            kInstallFlagForce, &rebootRequired)) {
        const DWORD bindErr = GetLastError();
        // Roll back newly created devnode so we never leave an orphan error entry in Device Manager
        if (!createdInstanceId.empty()) {
            removeSpecificDevNode(createdInstanceId);
        }
        std::cerr << "Error: Failed binding driver to ROOT\\PatchRibbonCable (Win32 error "
                  << bindErr << ").\n";
        return kCableExitBindFailed;
    }

    std::cout << "Patch Ribbon Virtual Audio Cable installed successfully"
              << (rebootRequired ? " (Windows restart recommended)." : ".") << "\n";
    return kCableExitOk;
}

bool infFileTargetsPatchRibbonCable(const std::filesystem::path& infFile) {
    std::ifstream in(infFile, std::ios::binary);
    if (!in) return false;
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (raw.empty()) return false;

    // Handle both UTF-8/ASCII and UTF-16LE OEM INF files in %SystemRoot%\INF
    std::string compact;
    compact.reserve(raw.size());
    for (char c : raw) {
        if (c != '\0') compact.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return compact.find("root\\patchribboncable") != std::string::npos;
}

int cmdUninstall() {
    if (!isProcessElevated()) {
        std::cerr << "Error: Administrator privileges are required to uninstall Patch Ribbon Virtual Audio Cable.\n";
        return kCableExitNotAdmin;
    }

    std::unordered_set<std::wstring> oemInfsToRemove;
    unsigned removedNodes = 0;

    {
        DevInfoGuard set(SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES));
        if (set.handle != INVALID_HANDLE_VALUE && set.handle) {
            for (DWORD i = 0; ; ++i) {
                SP_DEVINFO_DATA data{};
                data.cbSize = sizeof(data);
                if (!SetupDiEnumDeviceInfo(set.handle, i, &data)) break;
                if (!matchesPatchRibbonHwId(set.handle, data)) continue;

                const std::wstring oemInf = queryDevNodeOemInf(set.handle, data);
                if (!oemInf.empty()) oemInfsToRemove.insert(toLowerW(oemInf));

                if (SetupDiCallClassInstaller(DIF_REMOVE, set.handle, &data)) {
                    ++removedNodes;
                }
            }
        }
    }

    // Also locate any staged oem*.inf in %SystemRoot%\INF specifically targeting ROOT\PatchRibbonCable
    wchar_t winDirBuf[MAX_PATH]{};
    const UINT winLen = GetWindowsDirectoryW(winDirBuf, ARRAYSIZE(winDirBuf));
    if (winLen > 0 && winLen < ARRAYSIZE(winDirBuf)) {
        const std::filesystem::path infDir = std::filesystem::path(std::wstring(winDirBuf, winLen)) / L"INF";
        std::error_code ec;
        if (std::filesystem::exists(infDir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(infDir, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                const std::wstring fname = toLowerW(entry.path().filename().wstring());
                if (fname.rfind(L"oem", 0) == 0 && fname.size() > 7 &&
                    fname.substr(fname.size() - 4) == L".inf") {
                    if (infFileTargetsPatchRibbonCable(entry.path())) {
                        oemInfsToRemove.insert(fname);
                    }
                }
            }
        }
    }

    unsigned removedPackages = 0;
    for (const auto& oemInf : oemInfsToRemove) {
        if (SetupUninstallOEMInfW(oemInf.c_str(), SUOI_FORCEDELETE, nullptr)) {
            ++removedPackages;
        }
    }

    std::cout << "Uninstalled Patch Ribbon Virtual Audio Cable (removed "
              << removedNodes << " device node(s), " << removedPackages << " driver package(s)).\n";
    return kCableExitOk;
}

} // namespace

int wmain(int argc, wchar_t* argv[]) {
    SetConsoleOutputCP(CP_UTF8);
    if (argc < 2) {
        usage();
        return kCableExitUsage;
    }

    const std::wstring_view cmd(argv[1]);
    if (cmd == L"--help" || cmd == L"-h" || cmd == L"help") {
        usage();
        return kCableExitOk;
    }

    bool asJson = false;
    bool allowTestSigned = false;
    std::vector<std::wstring> positional;
    for (int i = 2; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--json") asJson = true;
        else if (arg == L"--allow-test-signed") allowTestSigned = true;
        else positional.emplace_back(arg);
    }

    if (cmd == L"status" && positional.empty()) {
        return cmdStatus(asJson);
    }
    if (cmd == L"verify" && positional.size() == 1) {
        return cmdVerify(std::filesystem::path(positional[0]), asJson);
    }
    if (cmd == L"install" && positional.size() == 1) {
        return cmdInstall(std::filesystem::path(positional[0]), allowTestSigned);
    }
    if (cmd == L"uninstall" && positional.empty()) {
        return cmdUninstall();
    }

    usage();
    return kCableExitUsage;
}
