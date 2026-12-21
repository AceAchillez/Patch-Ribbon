#include "cable_manager.hpp"

#include <windows.h>
#include <cfgmgr32.h>
#include <devguid.h>
#include <setupapi.h>
#include <shellapi.h>
#include <wincrypt.h>
#include <softpub.h>
#include <wintrust.h>

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <map>
#include <unordered_set>

namespace patch_ribbon {
namespace {

std::wstring toLowerW(std::wstring_view s) {
    std::wstring out(s);
    std::transform(out.begin(), out.end(), out.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return out;
}

bool containsI(std::wstring_view hay, std::wstring_view needle) {
    return toLowerW(hay).find(toLowerW(needle)) != std::wstring::npos;
}

std::wstring trimWide(std::wstring_view s) {
    std::size_t start = 0;
    while (start < s.size() && std::iswspace(s[start])) ++start;
    std::size_t end = s.size();
    while (end > start && std::iswspace(s[end - 1])) --end;
    return std::wstring(s.substr(start, end - start));
}

bool isNonDesignatorWord(std::wstring_view tok) {
    static constexpr std::wstring_view kWords[] = {
        L"out", L"output", L"in", L"input", L"playback", L"capture", L"render",
        L"speakers", L"speaker", L"microphone", L"mic", L"line", L"virtual",
        L"audio", L"driver", L"device", L"ribbon", L"addon"
    };
    for (const auto w : kWords) {
        if (tok == w) return true;
    }
    return false;
}

std::wstring readNextTokenAfter(const std::wstring& low, std::size_t pos) {
    while (pos < low.size() &&
        (low[pos] == L' ' || low[pos] == L'\t' || low[pos] == L'-' ||
         low[pos] == L'_' || low[pos] == L':' || low[pos] == L'#')) {
        ++pos;
    }
    std::size_t start = pos;
    while (pos < low.size() && std::iswalnum(low[pos])) {
        ++pos;
    }
    if (pos == start) return {};
    std::wstring tok = low.substr(start, pos - start);
    if (isNonDesignatorWord(tok)) return {};
    return tok;
}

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

std::wstring readDevRegString(HDEVINFO set, SP_DEVINFO_DATA& data, DWORD prop) {
    DWORD regType = 0;
    DWORD needed = 0;
    SetupDiGetDeviceRegistryPropertyW(set, &data, prop, &regType, nullptr, 0, &needed);
    if (needed < sizeof(wchar_t)) return {};
    std::vector<BYTE> buf(needed + sizeof(wchar_t), 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, &data, prop, &regType, buf.data(),
            static_cast<DWORD>(buf.size()), nullptr)) {
        return {};
    }
    return trimWide(reinterpret_cast<const wchar_t*>(buf.data()));
}

std::vector<std::wstring> readDevRegMultiSz(HDEVINFO set, SP_DEVINFO_DATA& data, DWORD prop) {
    DWORD regType = 0;
    DWORD needed = 0;
    SetupDiGetDeviceRegistryPropertyW(set, &data, prop, &regType, nullptr, 0, &needed);
    if (needed < sizeof(wchar_t)) return {};
    std::vector<BYTE> buf(needed + 2 * sizeof(wchar_t), 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, &data, prop, &regType, buf.data(),
            static_cast<DWORD>(buf.size()), nullptr)) {
        return {};
    }
    std::vector<std::wstring> result;
    const auto* cur = reinterpret_cast<const wchar_t*>(buf.data());
    const std::size_t maxChars = buf.size() / sizeof(wchar_t);
    std::size_t offset = 0;
    while (offset < maxChars && cur[offset] != L'\0') {
        std::wstring item(cur + offset);
        offset += item.size() + 1;
        item = trimWide(item);
        if (!item.empty()) result.push_back(std::move(item));
    }
    return result;
}

bool isMicrosoftKernelSigner(std::wstring_view subject) {
    const std::wstring low = toLowerW(trimWide(subject));
    return low == L"microsoft windows hardware compatibility publisher" ||
        low == L"microsoft windows" ||
        low.rfind(L"microsoft windows hardware compatibility", 0) == 0;
}

struct FileSignatureResult {
    bool hasSignature = false;
    bool trustVerified = false;
    bool microsoftSigned = false;
    bool tampered = false;
    std::wstring subject;
    std::wstring issuer;
};

std::wstring certSimpleName(PCCERT_CONTEXT cert, DWORD flags) {
    if (!cert) return {};
    wchar_t buf[256]{};
    const DWORD len = CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, flags, nullptr, buf, ARRAYSIZE(buf));
    if (len <= 1) return {};
    return trimWide(buf);
}

FileSignatureResult inspectFileSignature(const std::filesystem::path& filePath) {
    FileSignatureResult out{};
    std::error_code ec;
    if (filePath.empty() || !std::filesystem::exists(filePath, ec)) return out;

    const std::wstring widePath = filePath.wstring();
    WINTRUST_FILE_INFO fileInfo{};
    fileInfo.cbStruct = sizeof(fileInfo);
    fileInfo.pcwszFilePath = widePath.c_str();

    WINTRUST_DATA trustData{};
    trustData.cbStruct = sizeof(trustData);
    trustData.dwUIChoice = WTD_UI_NONE;
    trustData.fdwRevocationChecks = WTD_REVOKE_NONE;
    trustData.dwUnionChoice = WTD_CHOICE_FILE;
    trustData.pFile = &fileInfo;
    trustData.dwStateAction = WTD_STATEACTION_VERIFY;
    trustData.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    GUID actionGuid = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &actionGuid, &trustData);

    if (status == TRUST_E_BAD_DIGEST) {
        out.tampered = true;
    } else if (status == ERROR_SUCCESS) {
        out.hasSignature = true;
        out.trustVerified = true;
    } else if (status != TRUST_E_NOSIGNATURE &&
               status != TRUST_E_SUBJECT_FORM_UNKNOWN &&
               status != TRUST_E_PROVIDER_UNKNOWN) {
        // Signed with an untrusted/self-signed dev/test certificate (e.g. CERT_E_UNTRUSTEDROOT)
        out.hasSignature = true;
    }

    if (trustData.hWVTStateData) {
        if (CRYPT_PROVIDER_DATA* provData = WTHelperProvDataFromStateData(trustData.hWVTStateData)) {
            for (DWORD idx = 0; ; ++idx) {
                CRYPT_PROVIDER_SGNR* sgnr = WTHelperGetProvSignerFromChain(provData, idx, FALSE, 0);
                if (!sgnr) break;
                CRYPT_PROVIDER_CERT* provCert = WTHelperGetProvCertFromChain(sgnr, 0);
                if (provCert && provCert->pCert) {
                    const std::wstring subj = certSimpleName(provCert->pCert, 0);
                    const std::wstring iss = certSimpleName(provCert->pCert, CERT_NAME_ISSUER_FLAG);
                    if (out.subject.empty() && !subj.empty()) {
                        out.subject = subj;
                        out.issuer = iss;
                    }
                    if (out.trustVerified && isMicrosoftKernelSigner(subj)) {
                        out.microsoftSigned = true;
                        out.subject = subj;
                        out.issuer = iss;
                    }
                }
            }
        }
    }

    trustData.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &actionGuid, &trustData);

    // Fallback PKCS#7 inspection via CryptQueryObject (captures untrusted test-cert signer info and .cat files)
    if (out.subject.empty() && !out.tampered) {
        DWORD encoding = 0;
        DWORD contentType = 0;
        DWORD formatType = 0;
        HCERTSTORE hStore = nullptr;
        HCRYPTMSG hMsg = nullptr;
        const DWORD contentFlags = CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED | CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED;
        if (CryptQueryObject(CERT_QUERY_OBJECT_FILE, widePath.c_str(), contentFlags,
                CERT_QUERY_FORMAT_FLAG_BINARY, 0, &encoding, &contentType, &formatType,
                &hStore, &hMsg, nullptr)) {
            out.hasSignature = true;
            if (hMsg && hStore) {
                DWORD signerBytes = 0;
                if (CryptMsgGetParam(hMsg, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signerBytes) && signerBytes > 0) {
                    std::vector<BYTE> signerBuf(signerBytes);
                    if (CryptMsgGetParam(hMsg, CMSG_SIGNER_INFO_PARAM, 0, signerBuf.data(), &signerBytes)) {
                        const auto* signerInfo = reinterpret_cast<const CMSG_SIGNER_INFO*>(signerBuf.data());
                        CERT_INFO certLookup{};
                        certLookup.Issuer = signerInfo->Issuer;
                        certLookup.SerialNumber = signerInfo->SerialNumber;
                        if (PCCERT_CONTEXT cert = CertFindCertificateInStore(
                                hStore, X509_ASN_ENCODING | PKCS_7_ASN_ENCODING, 0,
                                CERT_FIND_SUBJECT_CERT, &certLookup, nullptr)) {
                            out.subject = certSimpleName(cert, 0);
                            out.issuer = certSimpleName(cert, CERT_NAME_ISSUER_FLAG);
                            if (out.trustVerified && isMicrosoftKernelSigner(out.subject)) {
                                out.microsoftSigned = true;
                            }
                            CertFreeCertificateContext(cert);
                        }
                    }
                }
            }
            if (hMsg) CryptMsgClose(hMsg);
            if (hStore) CertCloseStore(hStore, 0);
        }
    }

    return out;
}

std::string parseInfDriverVersion(const std::filesystem::path& infPath) {
    std::ifstream in(infPath);
    if (!in) return "0.5.0";
    std::string line;
    while (std::getline(in, line)) {
        auto comment = line.find(';');
        if (comment != std::string::npos) line.resize(comment);
        std::string low = line;
        std::transform(low.begin(), low.end(), low.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (low.find("driverver") == std::string::npos) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const auto comma = line.find(',', eq + 1);
        if (comma == std::string::npos) continue;
        std::string ver = line.substr(comma + 1);
        while (!ver.empty() && std::isspace(static_cast<unsigned char>(ver.front()))) ver.erase(ver.begin());
        while (!ver.empty() && std::isspace(static_cast<unsigned char>(ver.back()))) ver.pop_back();
        // Trim trailing ".0" on 4-part WDM versions like "0.5.0.0" -> "0.5.0"
        int dots = 0;
        for (char c : ver) if (c == '.') ++dots;
        if (dots == 3 && ver.size() > 2 && ver.substr(ver.size() - 2) == ".0") {
            ver.resize(ver.size() - 2);
        }
        if (ver == "0.4.0") return "0.5.0";
        if (!ver.empty()) return ver;
    }
    return "0.5.0";
}

std::wstring stripNumericInstancePrefix(std::wstring_view s) {
    std::wstring t = trimWide(s);
    std::size_t i = 0;
    while (i < t.size() && std::iswdigit(t[i])) ++i;
    if (i > 0 && i < t.size() && t[i] == L'-') {
        ++i;
        while (i < t.size() && std::iswspace(t[i])) ++i;
        return t.substr(i);
    }
    return t;
}

std::wstring extractParenthesizedAdapter(std::wstring_view endpointName) {
    const std::wstring trimmed = trimWide(endpointName);
    if (trimmed.empty() || trimmed.back() != L')') return {};
    int depth = 0;
    for (std::size_t i = trimmed.size(); i > 0; --i) {
        const wchar_t c = trimmed[i - 1];
        if (c == L')') ++depth;
        else if (c == L'(') {
            --depth;
            if (depth == 0) {
                const std::wstring inner = trimmed.substr(i, trimmed.size() - i - 1);
                return stripNumericInstancePrefix(inner);
            }
        }
    }
    return {};
}

std::wstring canonicalThirdPartyAdapterName(std::wstring_view rawName) {
    const std::wstring stripped = stripNumericInstancePrefix(rawName);
    if (containsI(stripped, L"steam streaming")) return L"Steam Streaming Audio";
    if (containsI(stripped, L"steelseries sonar") || containsI(stripped, L"sonar virtual")) {
        return L"SteelSeries Sonar Virtual Audio Device";
    }
    if (containsI(stripped, L"voicemeeter aux")) return L"VB-Audio VoiceMeeter AUX VAIO";
    if (containsI(stripped, L"voicemeeter vaio3")) return L"VB-Audio VoiceMeeter VAIO3";
    if (containsI(stripped, L"voicemeeter")) return L"VB-Audio VoiceMeeter VAIO";
    if (containsI(stripped, L"hi-fi cable")) return L"VB-Audio Hi-Fi Cable";
    if (containsI(stripped, L"vb-audio cable a") || containsI(stripped, L"cable-a")) return L"VB-Audio Cable A";
    if (containsI(stripped, L"vb-audio cable b") || containsI(stripped, L"cable-b")) return L"VB-Audio Cable B";
    if (containsI(stripped, L"vb-audio cable c") || containsI(stripped, L"cable-c")) return L"VB-Audio Cable C";
    if (containsI(stripped, L"vb-audio cable d") || containsI(stripped, L"cable-d")) return L"VB-Audio Cable D";
    if (containsI(stripped, L"vb-audio") || containsI(stripped, L"vb-cable") ||
        containsI(stripped, L"cable input") || containsI(stripped, L"cable output")) {
        return L"VB-Audio Virtual Cable";
    }
    if (containsI(stripped, L"omnibus") || containsI(stripped, L"audiomovers")) return L"Audiomovers Omnibus";
    if (containsI(stripped, L"shure virtual")) return L"Shure Virtual Audio";
    return stripped;
}

std::wstring adapterNameFromWasapiEndpoint(std::wstring_view endpointName) {
    const std::wstring paren = extractParenthesizedAdapter(endpointName);
    if (!paren.empty()) return canonicalThirdPartyAdapterName(paren);
    return canonicalThirdPartyAdapterName(endpointName);
}

bool isPatchRibbonPnpNode(const PnpCableDevice& dev) {
    for (const auto& hw : dev.hardwareIds) {
        if (containsI(hw, L"patchribboncable")) return true;
    }
    return containsI(dev.friendlyName, L"patch ribbon") && containsI(dev.friendlyName, L"cable");
}

bool isThirdPartyVirtualPnpNode(const PnpCableDevice& dev) {
    if (dev.isPatchRibbon) return false;
    // Skip built-in Microsoft KS proxy/system devices
    if (toLowerW(dev.manufacturer).rfind(L"microsoft", 0) == 0) return false;
    for (const auto& hw : dev.hardwareIds) {
        const std::wstring lowHw = toLowerW(hw);
        if (lowHw.rfind(L"sw\\", 0) == 0) return false;
        if (lowHw.find(L"vbmmecable") != std::wstring::npos ||
            lowHw.find(L"vbcable") != std::wstring::npos ||
            lowHw.find(L"voicemeeter") != std::wstring::npos ||
            lowHw.find(L"sonar") != std::wstring::npos ||
            lowHw.find(L"steamstreaming") != std::wstring::npos) {
            return true;
        }
    }
    const std::wstring combined = dev.friendlyName + L" " + dev.manufacturer;
    return containsI(combined, L"vb-audio") ||
        containsI(combined, L"vb-cable") ||
        containsI(combined, L"voicemeeter") ||
        containsI(combined, L"hi-fi cable") ||
        containsI(combined, L"steelseries sonar") ||
        containsI(combined, L"sonar virtual") ||
        containsI(combined, L"shure virtual") ||
        containsI(combined, L"omnibus") ||
        containsI(combined, L"audiomovers") ||
        containsI(combined, L"virtual audio cable") ||
        containsI(combined, L"steam streaming") ||
        containsI(combined, L"wave link") ||
        containsI(combined, L"blackhole");
}

std::wstring cliExitCodeMessage(DWORD code, bool isInstall) {
    switch (code) {
    case kCableExitNotAdmin:
        return L"Administrator permission is required to modify virtual audio drivers.";
    case kCableExitMissingFiles:
        return L"Bundled driver files (.inf / .sys) are missing.";
    case kCableExitSignatureBlocked:
        return L"Windows 11 Secure Boot requires a Microsoft WHQL/Attestation-signed kernel driver package.";
    case kCableExitStageFailed:
        return L"Windows Driver Store rejected staging PatchRibbonCable.inf (check signature policy).";
    case kCableExitBindFailed:
        return L"Windows PnP could not activate ROOT\\PatchRibbonCable.";
    default:
        return isInstall
            ? (L"Driver installer exited with code " + std::to_wstring(code) + L".")
            : (L"Driver uninstaller exited with code " + std::to_wstring(code) + L".");
    }
}

} // namespace

CableManager::CableManager(CompletionCallback onAsyncComplete)
    : stopEvent(makeEvent(true)), onComplete(std::move(onAsyncComplete)) {}

CableManager::~CableManager() {
    if (stopEvent) SetEvent(stopEvent.get());
    if (worker.joinable()) worker.join();
}

std::wstring CableManager::lastError() const {
    std::lock_guard lock(mutex);
    return lastErrorText;
}

std::wstring CableManager::extractPatchRibbonCableDesignator(std::wstring_view name) {
    if (!isPatchRibbonCableName(name)) return {};
    const std::wstring low = toLowerW(name);

    const auto prcPos = low.find(L"patch ribbon cable");
    if (prcPos != std::wstring::npos) {
        std::wstring tok = readNextTokenAfter(low, prcPos + std::wstring_view(L"patch ribbon cable").size());
        if (!tok.empty()) return tok;
    }

    // Fallback for pin-first naming like "Cable A Out (Patch Ribbon Virtual Audio Cable)"
    std::size_t searchFrom = 0;
    while (searchFrom < low.size()) {
        const auto cPos = low.find(L"cable", searchFrom);
        if (cPos == std::wstring::npos) break;
        const bool wordStart = (cPos == 0 || !std::iswalnum(low[cPos - 1]));
        const std::size_t after = cPos + 5;
        const bool wordEnd = (after >= low.size() || !std::iswalnum(low[after]));
        if (wordStart && wordEnd) {
            std::wstring tok = readNextTokenAfter(low, after);
            if (!tok.empty()) return tok;
        }
        searchFrom = after;
    }
    return {};
}

bool CableManager::isSamePatchRibbonCablePair(std::wstring_view srcName, std::wstring_view dstName) {
    if (!isPatchRibbonCableName(srcName) || !isPatchRibbonCableName(dstName)) return false;
    return extractPatchRibbonCableDesignator(srcName) == extractPatchRibbonCableDesignator(dstName);
}

std::filesystem::path CableManager::executableDirectory() {
    wchar_t buf[32768]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
    if (len == 0 || len >= ARRAYSIZE(buf)) return std::filesystem::current_path();
    return std::filesystem::path(std::wstring(buf, len)).parent_path();
}

std::filesystem::path CableManager::findBundledDriverDirectory() {
    const auto exeDir = executableDirectory();
    const std::filesystem::path candidates[] = {
        exeDir / L"drivers" / L"PatchRibbonCable",
        exeDir / L".." / L"drivers" / L"PatchRibbonCable",
        exeDir / L".." / L".." / L"drivers" / L"PatchRibbonCable",
        exeDir / L"drivers" / L"windows" / L"PatchRibbonCable",
        exeDir / L".." / L"drivers" / L"windows" / L"PatchRibbonCable",
        exeDir / L".." / L".." / L"drivers" / L"windows" / L"PatchRibbonCable"
    };

    std::filesystem::path infOnlyFallback;
    std::error_code ec;
    for (const auto& rawDir : candidates) {
        const auto dir = std::filesystem::weakly_canonical(rawDir, ec);
        const auto& probe = ec ? rawDir : dir;
        const auto inf = probe / L"PatchRibbonCable.inf";
        if (!std::filesystem::exists(inf, ec)) continue;
        if (std::filesystem::exists(probe / L"PatchRibbonCable.sys", ec) ||
            std::filesystem::exists(probe / L"amd64" / L"PatchRibbonCable.sys", ec) ||
            std::filesystem::exists(probe / L"x64" / L"PatchRibbonCable.sys", ec)) {
            return probe;
        }
        if (infOnlyFallback.empty()) infOnlyFallback = probe;
    }
    return infOnlyFallback;
}

std::filesystem::path CableManager::findCliHelperExecutable() {
    const auto exeDir = executableDirectory();
    const std::filesystem::path candidates[] = {
        exeDir / L"cli" / L"patch-ribbon-cable.exe",
        exeDir / L"patch-ribbon-cable.exe",
        exeDir / L".." / L"cli" / L"patch-ribbon-cable.exe"
    };
    std::error_code ec;
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c, ec)) {
            const auto canon = std::filesystem::weakly_canonical(c, ec);
            return ec ? c : canon;
        }
    }
    return {};
}

DriverPackageInfo CableManager::inspectDriverDirectory(const std::filesystem::path& dir) {
    DriverPackageInfo info{};
    std::error_code ec;
    if (dir.empty() || !std::filesystem::exists(dir, ec)) {
        info.signingStatus = "not_bundled";
        return info;
    }

    info.directoryFound = true;
    info.dirPath = dir;
    info.infPath = dir / L"PatchRibbonCable.inf";
    info.infPresent = std::filesystem::exists(info.infPath, ec);
    if (info.infPresent) {
        info.version = parseInfDriverVersion(info.infPath);
    }

    const std::filesystem::path sysCandidates[] = {
        dir / L"PatchRibbonCable.sys",
        dir / L"amd64" / L"PatchRibbonCable.sys",
        dir / L"x64" / L"PatchRibbonCable.sys"
    };
    for (const auto& s : sysCandidates) {
        if (std::filesystem::exists(s, ec)) {
            info.sysPath = s;
            info.sysPresent = true;
            break;
        }
    }

    const std::filesystem::path catCandidates[] = {
        dir / L"PatchRibbonCable.cat",
        dir / L"patchribboncable.cat"
    };
    for (const auto& c : catCandidates) {
        if (std::filesystem::exists(c, ec)) {
            info.catPath = c;
            info.catPresent = true;
            break;
        }
    }

    if (!info.infPresent && !info.sysPresent) {
        info.signingStatus = "not_bundled";
        return info;
    }

    if (!info.sysPresent) {
        info.signingStatus = "unsigned_source_only";
        return info;
    }

    const FileSignatureResult catSig = info.catPresent ? inspectFileSignature(info.catPath) : FileSignatureResult{};
    const FileSignatureResult sysSig = inspectFileSignature(info.sysPath);

    if (catSig.tampered || sysSig.tampered) {
        info.signatureTampered = true;
        info.signingStatus = "unsigned_source_only";
        return info;
    }

    if (sysSig.microsoftSigned) {
        info.microsoftSigned = true;
        info.trustVerified = true;
        info.signerSubject = sysSig.subject;
        info.signerIssuer = sysSig.issuer;
        info.signingStatus = "signed_whql";
    } else if (catSig.hasSignature || sysSig.hasSignature) {
        info.trustVerified = (info.catPresent ? catSig.trustVerified : sysSig.trustVerified);
        info.signerSubject = !sysSig.subject.empty() ? sysSig.subject : catSig.subject;
        info.signerIssuer = !sysSig.issuer.empty() ? sysSig.issuer : catSig.issuer;
        info.signingStatus = "signed_dev";
    } else {
        info.signingStatus = "unsigned_source_only";
    }

    return info;
}

DriverPackageInfo CableManager::inspectBundledDriver() {
    return inspectDriverDirectory(findBundledDriverDirectory());
}

bool CableManager::isWindowsTestSigningEnabled() {
    struct SystemCodeIntegrityInfo {
        ULONG length;
        ULONG codeIntegrityOptions;
    };
    using NtQuerySystemInformationFn = LONG(WINAPI*)(ULONG, PVOID, ULONG, PULONG);

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return false;
    const auto fn = reinterpret_cast<NtQuerySystemInformationFn>(
        GetProcAddress(ntdll, "NtQuerySystemInformation"));
    if (!fn) return false;

    constexpr ULONG kSystemCodeIntegrityInformation = 103; // 0x67
    constexpr ULONG kCodeIntegrityOptionTestSign = 0x02;
    SystemCodeIntegrityInfo info{sizeof(SystemCodeIntegrityInfo), 0};
    ULONG retLen = 0;
    if (fn(kSystemCodeIntegrityInformation, &info, sizeof(info), &retLen) < 0) {
        return false;
    }
    return (info.codeIntegrityOptions & kCodeIntegrityOptionTestSign) != 0;
}

std::string CableManager::describePnpProblem(ULONG problemCode) {
    switch (problemCode) {
    case 0: return "";
    case CM_PROB_FAILED_START: return "Device failed to start (Code 10)";
    case CM_PROB_NEED_RESTART: return "Windows restart required (Code 14)";
    case CM_PROB_REINSTALL: return "Driver requires reinstall (Code 18)";
    case CM_PROB_DISABLED: return "Disabled in Device Manager (Code 22)";
    case CM_PROB_FAILED_INSTALL: return "Driver not installed (Code 28)";
    case CM_PROB_FAILED_ADD: return "Duplicate or conflicting driver node (Code 31)";
    case CM_PROB_DISABLED_SERVICE: return "Driver service disabled (Code 32)";
    case CM_PROB_DRIVER_FAILED_PRIOR_UNLOAD: return "Previous driver instance still in memory (Code 38)";
    case CM_PROB_DRIVER_FAILED_LOAD: return "Kernel driver failed to load (Code 39)";
    case CM_PROB_PHANTOM: return "Device not currently connected (Code 45)";
    case CM_PROB_UNSIGNED_DRIVER: return "Blocked by Windows Driver Signature Enforcement (Code 52)";
    default: return "Device Manager problem (Code " + std::to_string(problemCode) + ")";
    }
}

std::vector<PnpCableDevice> CableManager::enumerateVirtualCablePnpDevices() {
    std::vector<PnpCableDevice> out;
    std::unordered_set<std::wstring> seenInstances;

    auto scanSet = [&](HDEVINFO rawSet, bool rootScanOnly) {
        DevInfoGuard guard(rawSet);
        if (guard.handle == INVALID_HANDLE_VALUE || guard.handle == nullptr) return;

        for (DWORD idx = 0; ; ++idx) {
            SP_DEVINFO_DATA data{};
            data.cbSize = sizeof(data);
            if (!SetupDiEnumDeviceInfo(guard.handle, idx, &data)) break;

            wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
            if (!SetupDiGetDeviceInstanceIdW(guard.handle, &data, instBuf, ARRAYSIZE(instBuf), nullptr)) {
                continue;
            }
            const std::wstring instKey = toLowerW(instBuf);
            if (seenInstances.find(instKey) != seenInstances.end()) continue;

            PnpCableDevice dev;
            dev.instanceId = instBuf;
            dev.friendlyName = readDevRegString(guard.handle, data, SPDRP_FRIENDLYNAME);
            if (dev.friendlyName.empty()) {
                dev.friendlyName = readDevRegString(guard.handle, data, SPDRP_DEVICEDESC);
            }
            dev.manufacturer = readDevRegString(guard.handle, data, SPDRP_MFG);
            dev.hardwareIds = readDevRegMultiSz(guard.handle, data, SPDRP_HARDWAREID);

            ULONG status = 0;
            ULONG problem = 0;
            if (CM_Get_DevNode_Status(&status, &problem, data.DevInst, 0) == CR_SUCCESS) {
                dev.hasProblem = ((status & DN_HAS_PROBLEM) != 0) || (problem != 0);
                dev.problemCode = problem;
                dev.started = ((status & DN_STARTED) != 0) && !dev.hasProblem;
            }

            dev.isPatchRibbon = isPatchRibbonPnpNode(dev);
            if (rootScanOnly && !dev.isPatchRibbon) continue;
            if (!dev.isPatchRibbon && !isThirdPartyVirtualPnpNode(dev)) continue;

            seenInstances.insert(instKey);
            out.push_back(std::move(dev));
        }
    };

    // 1. Check ROOT enumerator for ROOT\PatchRibbonCable even if before MEDIA class bind
    scanSet(SetupDiGetClassDevsW(nullptr, L"ROOT", nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT), true);
    // 2. Scan active MEDIA class PnP devices for Patch Ribbon Cable + third-party virtual audio drivers
    scanSet(SetupDiGetClassDevsW(&GUID_DEVCLASS_MEDIA, nullptr, nullptr, DIGCF_PRESENT), false);

    return out;
}

Json CableManager::statusJson(const std::vector<Endpoint>& outputs, const std::vector<Endpoint>& inputs) {
    const DriverPackageInfo pkg = inspectBundledDriver();
    const auto pnpDevices = enumerateVirtualCablePnpDevices();

    bool pnpInstalled = false;
    bool pnpStarted = false;
    bool pnpHasProblem = false;
    ULONG pnpProblemCode = 0;

    struct ThirdPartyGroup {
        std::wstring name;
        std::wstring playbackId;
        std::wstring captureId;
        bool playbackIsAux16Ch = false;
        unsigned channels = 0;
        unsigned sampleRate = 0;
        unsigned bitDepth = 0;
        bool isFloat = false;
        unsigned playbackRate = 0;
        unsigned captureRate = 0;
        unsigned playbackBits = 0;
        unsigned captureBits = 0;
        unsigned pnpHealthyCount = 0;
        unsigned pnpProblemCount = 0;
        ULONG firstProblemCode = 0;
    };
    std::map<std::wstring, ThirdPartyGroup> thirdPartyMap;

    for (const auto& dev : pnpDevices) {
        if (dev.isPatchRibbon) {
            pnpInstalled = true;
            if (dev.started) pnpStarted = true;
            if (dev.hasProblem) {
                pnpHasProblem = true;
                if (pnpProblemCode == 0) pnpProblemCode = dev.problemCode;
            }
        } else {
            const std::wstring canon = canonicalThirdPartyAdapterName(
                dev.friendlyName.empty() ? dev.manufacturer : dev.friendlyName);
            if (canon.empty()) continue;
            const std::wstring key = toLowerW(canon);
            auto& g = thirdPartyMap[key];
            if (g.name.empty()) g.name = canon;
            if (dev.hasProblem) {
                ++g.pnpProblemCount;
                if (g.firstProblemCode == 0) g.firstProblemCode = dev.problemCode;
            } else if (dev.started) {
                ++g.pnpHealthyCount;
            }
        }
    }

    struct PatchCablePair {
        std::string id;
        std::wstring name;
        std::wstring playbackId;
        std::wstring captureId;
        unsigned channels = 2;
        unsigned sampleRate = 48000;
        unsigned bitDepth = 24;
        bool isFloat = false;
    };
    std::map<std::string, PatchCablePair> prPairs;

    auto registerPatchEndpoint = [&](const Endpoint& ep, bool isCapture) {
        std::wstring desig = extractPatchRibbonCableDesignator(ep.name);
        if (desig.empty()) desig = L"a";
        const std::string idStr = "cable-" + toUtf8(desig);
        auto& pair = prPairs[idStr];
        if (pair.id.empty()) {
            pair.id = idStr;
            std::wstring upperDesig = desig;
            std::transform(upperDesig.begin(), upperDesig.end(), upperDesig.begin(),
                [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });
            pair.name = L"Patch Ribbon Cable " + upperDesig;
        }
        if (isCapture) {
            pair.captureId = ep.id;
            if (pair.playbackId.empty()) {
                pair.channels = ep.channels;
                pair.sampleRate = ep.sampleRate;
                pair.bitDepth = ep.bitDepth;
                pair.isFloat = ep.isFloat;
            }
        } else {
            pair.playbackId = ep.id;
            pair.channels = ep.channels;
            pair.sampleRate = ep.sampleRate;
            pair.bitDepth = ep.bitDepth;
            pair.isFloat = ep.isFloat;
        }
    };

    auto registerThirdPartyEndpoint = [&](const Endpoint& ep, bool isCapture) {
        const std::wstring canon = adapterNameFromWasapiEndpoint(ep.name);
        if (canon.empty()) return;
        const std::wstring key = toLowerW(canon);
        auto& g = thirdPartyMap[key];
        if (g.name.empty()) g.name = canon;
        const bool isAux16Ch = containsI(ep.name, L"16ch");
        if (isCapture) {
            if (g.captureId.empty()) {
                g.captureId = ep.id;
                g.captureRate = ep.sampleRate;
                g.captureBits = ep.bitDepth;
                if (g.playbackId.empty()) {
                    g.channels = ep.channels;
                    g.sampleRate = ep.sampleRate;
                    g.bitDepth = ep.bitDepth;
                    g.isFloat = ep.isFloat;
                }
            }
        } else {
            if (g.playbackId.empty() || (g.playbackIsAux16Ch && !isAux16Ch)) {
                g.playbackId = ep.id;
                g.playbackIsAux16Ch = isAux16Ch;
                g.channels = ep.channels;
                g.sampleRate = ep.sampleRate;
                g.bitDepth = ep.bitDepth;
                g.isFloat = ep.isFloat;
                g.playbackRate = ep.sampleRate;
                g.playbackBits = ep.bitDepth;
            }
        }
    };

    for (const auto& ep : outputs) {
        if (ep.isPatchRibbonCable || isPatchRibbonCableName(ep.name)) {
            registerPatchEndpoint(ep, false);
        } else if (ep.isVirtual || isVirtualEndpointName(ep.name)) {
            registerThirdPartyEndpoint(ep, false);
        }
    }
    for (const auto& ep : inputs) {
        if (ep.isPatchRibbonCable || isPatchRibbonCableName(ep.name)) {
            registerPatchEndpoint(ep, true);
        } else if (ep.isVirtual || isVirtualEndpointName(ep.name)) {
            registerThirdPartyEndpoint(ep, true);
        }
    }

    Json prArr = Json::array();
    unsigned onlinePairs = 0;
    unsigned detectedChannelsPerCable = 2;
    for (const auto& [k, p] : prPairs) {
        const bool online = !p.playbackId.empty() && !p.captureId.empty();
        if (online) ++onlinePairs;
        if (p.channels > 0) detectedChannelsPerCable = p.channels;
        Json item = Json::object();
        item["id"] = p.id;
        item["name"] = p.name;
        item["playbackId"] = p.playbackId;
        item["captureId"] = p.captureId;
        item["channels"] = p.channels;
        item["sampleRate"] = p.sampleRate;
        item["bitDepth"] = p.bitDepth;
        item["isFloat"] = p.isFloat;
        item["online"] = online;
        prArr.push(std::move(item));
    }

    std::vector<const ThirdPartyGroup*> sortedTp;
    sortedTp.reserve(thirdPartyMap.size());
    for (const auto& [k, g] : thirdPartyMap) sortedTp.push_back(&g);
    std::sort(sortedTp.begin(), sortedTp.end(), [](const ThirdPartyGroup* a, const ThirdPartyGroup* b) {
        const bool aOnline = !a->playbackId.empty() && !a->captureId.empty();
        const bool bOnline = !b->playbackId.empty() && !b->captureId.empty();
        if (aOnline != bOnline) return aOnline > bOnline;
        const bool aAny = !a->playbackId.empty() || !a->captureId.empty();
        const bool bAny = !b->playbackId.empty() || !b->captureId.empty();
        if (aAny != bAny) return aAny > bAny;
        return a->name < b->name;
    });

    Json tpArr = Json::array();
    for (const ThirdPartyGroup* gp : sortedTp) {
        const auto& g = *gp;
        const bool bothEndpoints = !g.playbackId.empty() && !g.captureId.empty();
        const bool anyEndpoint = !g.playbackId.empty() || !g.captureId.empty();
        bool healthy = bothEndpoints && (g.pnpProblemCount == 0 || g.pnpHealthyCount > 0);
        std::string warning;

        auto appendWarn = [&](const std::string& msg) {
            if (msg.empty()) return;
            if (!warning.empty()) warning += ' ';
            warning += msg;
        };

        if (g.pnpProblemCount > 0 && bothEndpoints && g.pnpHealthyCount > 0) {
            appendWarn("Duplicate Device Manager entry has an error (" +
                describePnpProblem(g.firstProblemCode) + "); active cable pair is working.");
        } else if (g.pnpProblemCount > 0) {
            healthy = false;
            appendWarn("Device Manager reports an error: " + describePnpProblem(g.firstProblemCode) + ".");
        }

        if (!bothEndpoints) {
            healthy = false;
            if (!anyEndpoint) {
                appendWarn("Playback and capture endpoints are disabled or offline in Windows Sound.");
            } else if (g.playbackId.empty()) {
                appendWarn("Playback endpoint is disabled or offline in Windows Sound.");
            } else {
                appendWarn("Capture endpoint is disabled or offline in Windows Sound.");
            }
        } else if (g.playbackRate > 0 && g.captureRate > 0 &&
                   (g.playbackRate != g.captureRate ||
                    (g.playbackBits > 0 && g.captureBits > 0 && g.playbackBits != g.captureBits))) {
            appendWarn("Playback (" + std::to_string(g.playbackRate) + " Hz / " +
                std::to_string(g.playbackBits) + "-bit) and capture (" +
                std::to_string(g.captureRate) + " Hz / " + std::to_string(g.captureBits) +
                "-bit) formats differ in Windows Sound.");
        }

        Json item = Json::object();
        item["name"] = g.name;
        item["playbackId"] = g.playbackId;
        item["captureId"] = g.captureId;
        item["channels"] = g.channels;
        item["sampleRate"] = g.sampleRate;
        item["bitDepth"] = g.bitDepth;
        item["isFloat"] = g.isFloat;
        item["healthy"] = healthy;
        item["warning"] = warning;
        tpArr.push(std::move(item));
    }

    const bool installed = pnpInstalled || !prPairs.empty();
    const bool active = (onlinePairs > 0) && (!pnpInstalled || pnpStarted || !pnpHasProblem);
    const bool bundledAvailable = pkg.infPresent && pkg.sysPresent && !pkg.signatureTampered;

    bool busy = false;
    std::wstring errSnapshot;
    std::wstring noteSnapshot;
    int prefCables = 2;
    {
        std::lock_guard lock(mutex);
        busy = busyFlag.load(std::memory_order_relaxed);
        if (installed && active && lastErrorText.empty()) {
            // Keep clean when healthy
        }
        errSnapshot = lastErrorText;
        noteSnapshot = configNoteText;
        prefCables = preferredCableCount;
    }

    std::string statusText;
    std::string actionHint;

    if (busy) {
        statusText = "Updating Patch Ribbon Virtual Audio Cable driver...";
        actionHint = "Approve the Windows Administrator prompt if shown and wait for PnP setup to complete.";
    } else if (installed && active) {
        statusText = "Patch Ribbon Virtual Audio Cable active (" + std::to_string(onlinePairs) +
            (onlinePairs == 1 ? " stereo cable online)" : " stereo cables online)");
        actionHint = "Route any app to Patch Ribbon Cable In, then choose Patch Ribbon Cable Out as the microphone/input in Discord, OBS, or Zoom.";
    } else if (installed && !active) {
        if (pnpHasProblem) {
            statusText = "Driver installed with Device Manager warning";
            actionHint = describePnpProblem(pnpProblemCode) +
                ". If blocked by Secure Boot signature policy, uninstall or install a Microsoft WHQL-signed package.";
        } else {
            statusText = "Driver installed - endpoints disabled or waiting for audio service";
            actionHint = "Enable Patch Ribbon Cable playback and recording devices in Windows Sound Settings.";
        }
    } else {
        if (bundledAvailable && pkg.signingStatus == "signed_whql") {
            statusText = "Optional add-on ready to install (Microsoft WHQL-signed)";
            actionHint = "Click Install to add Patch Ribbon Cable A and Cable B (Administrator approval required once).";
        } else if (bundledAvailable && pkg.signingStatus == "signed_dev") {
            if (isWindowsTestSigningEnabled()) {
                statusText = "Test-signed driver bundled (Windows Test Signing enabled)";
                actionHint = "Development build: test-signed driver can be installed for WDK verification.";
            } else {
                statusText = "Development-signed driver bundled (blocked by Windows 11 Secure Boot)";
                actionHint = "Windows 11 Secure Boot requires a Microsoft WHQL/Attestation-signed driver package.";
            }
        } else {
            statusText = !thirdPartyMap.empty()
                ? "Not installed - third-party virtual cable ready"
                : "Not installed (WHQL-signed driver package not bundled)";
            actionHint = !thirdPartyMap.empty()
                ? "Windows 11 requires Microsoft WHQL kernel signing for Patch Ribbon Cable. Your existing virtual cable below works natively with Patch Ribbon."
                : "Windows 11 Secure Boot requires a Microsoft WHQL/Attestation-signed kernel driver package to install Patch Ribbon Cable.";
        }
    }

    if (!noteSnapshot.empty() && !busy) {
        actionHint = toUtf8(noteSnapshot);
    }

    const int cableCount = !prPairs.empty()
        ? static_cast<int>(prPairs.size())
        : std::clamp(prefCables, 1, 2);

    Json out = Json::object();
    out["platform"] = "windows";
    out["installed"] = installed;
    out["active"] = active;
    out["bundledAvailable"] = bundledAvailable;
    out["signingStatus"] = pkg.signingStatus;
    out["version"] = pkg.version;
    out["cableCount"] = cableCount;
    out["maxCables"] = 2;
    out["channelsPerCable"] = static_cast<int>(detectedChannelsPerCable);
    out["patchRibbonCables"] = std::move(prArr);
    out["thirdPartyCables"] = std::move(tpArr);
    out["statusText"] = statusText;
    out["actionHint"] = actionHint;
    out["busy"] = busy;
    out["lastError"] = errSnapshot;
    return out;
}

void CableManager::configureAddon(int requestedCables, int requestedChannels, std::wstring& outMessage) {
    std::lock_guard lock(mutex);
    preferredCableCount = std::clamp(requestedCables > 0 ? requestedCables : 2, 1, 2);
    if ((requestedCables > 0 && requestedCables != 2) ||
        (requestedChannels > 0 && requestedChannels != 2)) {
        configNoteText = L"Windows WDM WaveRT driver provides 2 fixed stereo cables (Cable A & Cable B); sample rate and bit depth (16/24/32-bit, 44.1-192 kHz) follow Windows Sound Settings.";
    } else {
        configNoteText = L"Patch Ribbon Cable on Windows provides 2 stereo cables (Cable A & Cable B); adjust bit depth and sample rate in Windows Sound Settings.";
    }
    outMessage = configNoteText;
}

bool CableManager::installBundledDriver(HWND parentHwnd, bool allowTestSigned, std::wstring& outError) {
    const DriverPackageInfo pkg = inspectBundledDriver();

    auto reject = [&](std::wstring msg) -> bool {
        {
            std::lock_guard lock(mutex);
            lastErrorText = msg;
        }
        outError = std::move(msg);
        return false;
    };

    if (busyFlag.load(std::memory_order_acquire)) {
        outError = L"A virtual cable driver operation is already running.";
        return false;
    }

    if (!pkg.infPresent || !pkg.sysPresent) {
        return reject(L"Patch Ribbon Virtual Audio Cable binary (.sys) is not bundled in this build. Windows 11 Secure Boot requires a compiled, Microsoft WHQL/Attestation-signed driver package.");
    }
    if (pkg.signatureTampered) {
        return reject(L"Bundled driver signature digest verification failed. Refusing to install modified binary.");
    }
    if (pkg.signingStatus == "unsigned_source_only") {
        return reject(L"Bundled PatchRibbonCable.sys is unsigned. Windows 11 Secure Boot requires a Microsoft WHQL/Attestation-signed kernel driver package.");
    }
    if (pkg.signingStatus != "signed_whql") {
        if (!allowTestSigned) {
            return reject(L"Bundled driver is signed with a development/test certificate rather than Microsoft WHQL/Attestation. Windows 11 Secure Boot blocks non-Microsoft kernel drivers.");
        }
        if (!isWindowsTestSigningEnabled()) {
            return reject(L"Windows Test Signing Mode is not enabled on this PC. Windows 11 Secure Boot / Driver Signature Enforcement requires a Microsoft WHQL/Attestation-signed driver package.");
        }
    }

    const auto cliExe = findCliHelperExecutable();
    if (cliExe.empty()) {
        return reject(L"Could not locate patch-ribbon-cable.exe helper alongside PatchRibbon.exe.");
    }

    std::wstring params = L"install \"" + pkg.dirPath.wstring() + L"\"";
    if (allowTestSigned) params += L" --allow-test-signed";

    launchElevatedCliAsync(parentHwnd, cliExe, std::move(params), true);
    outError.clear();
    return true;
}

bool CableManager::uninstallDriver(HWND parentHwnd, std::wstring& outError) {
    if (busyFlag.load(std::memory_order_acquire)) {
        outError = L"A virtual cable driver operation is already running.";
        return false;
    }

    const auto cliExe = findCliHelperExecutable();
    if (cliExe.empty()) {
        const std::wstring msg = L"Could not locate patch-ribbon-cable.exe helper alongside PatchRibbon.exe.";
        {
            std::lock_guard lock(mutex);
            lastErrorText = msg;
        }
        outError = msg;
        return false;
    }

    launchElevatedCliAsync(parentHwnd, cliExe, L"uninstall", false);
    outError.clear();
    return true;
}

void CableManager::launchElevatedCliAsync(HWND parentHwnd, const std::filesystem::path& cliExe,
    std::wstring parameters, bool isInstall) {
    {
        std::lock_guard lock(mutex);
        if (worker.joinable()) {
            worker.join();
        }
        busyFlag.store(true, std::memory_order_release);
        lastErrorText.clear();
        configNoteText.clear();

        const std::wstring exeStr = cliExe.wstring();
        const std::wstring workDir = cliExe.parent_path().wstring();

        worker = std::thread([this, parentHwnd, exeStr, workDir, params = std::move(parameters), isInstall] {
            const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            struct ComUninit {
                bool active = false;
                ~ComUninit() { if (active) CoUninitialize(); }
            } comGuard{SUCCEEDED(comHr)};

            std::wstring errText;
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_NOCLOSEPROCESS;
            sei.hwnd = parentHwnd;
            sei.lpVerb = L"runas";
            sei.lpFile = exeStr.c_str();
            sei.lpParameters = params.c_str();
            sei.lpDirectory = workDir.c_str();
            sei.nShow = SW_HIDE;

            if (!ShellExecuteExW(&sei)) {
                const DWORD err = GetLastError();
                if (err == ERROR_CANCELLED) {
                    errText = L"Administrator approval was cancelled.";
                } else {
                    errText = L"Could not launch elevated driver helper (Win32 error " + std::to_wstring(err) + L").";
                }
            } else if (sei.hProcess) {
                Handle proc(sei.hProcess);
                const HANDLE waits[] = {stopEvent.get(), proc.get()};
                const DWORD waitRes = WaitForMultipleObjects(2, waits, FALSE, 120000);
                if (waitRes == WAIT_OBJECT_0) {
                    return; // Shutting down
                } else if (waitRes == WAIT_TIMEOUT) {
                    errText = L"Timed out waiting for Windows PnP driver setup to complete.";
                } else {
                    DWORD exitCode = 1;
                    if (GetExitCodeProcess(proc.get(), &exitCode) && exitCode != 0) {
                        errText = cliExitCodeMessage(exitCode, isInstall);
                    }
                }
            }

            CompletionCallback cb;
            {
                std::lock_guard lock(mutex);
                lastErrorText = std::move(errText);
                busyFlag.store(false, std::memory_order_release);
                cb = onComplete;
            }
            if (cb) cb();
        });
    }
}

} // namespace patch_ribbon
