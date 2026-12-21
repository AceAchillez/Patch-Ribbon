#include "../native/Desk.hpp"
#include "cable_manager.hpp"
#include "engine.hpp"
#include "patch-ribbon-version.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <string_view>

namespace {
using namespace patch_ribbon;
using namespace ribbon;

constexpr int hotkeyId = 4001;
constexpr auto windowMarker = L"PatchRibbonNativeDesk";
const UINT reopenMessage = RegisterWindowMessageW(L"PatchRibbonShowWindow");

QJsonValue convert(const Json& v) {
    if (v.isString()) return QString::fromStdString(std::get<std::string>(v.data));
    if (v.isNumber()) return v.asDouble();
    if (v.isBool()) return v.asBool();
    if (v.isArray()) {
        Array out;
        for (const auto& item : v.arr()) out.append(convert(item));
        return out;
    }
    Object out;
    if (v.isObject()) {
        for (const auto& [k,item] : v.obj()) out.insert(QString::fromStdString(k),convert(item));
    }
    return out;
}

class WindowsEngine final : public Engine, public QAbstractNativeEventFilter {
    RoutingEngine audio;
    Object cachedCableAddon;
    std::atomic<bool> cableRefreshRequested{true};
    uint64_t lastCableDeviceGen = 0;
    std::size_t lastCableOutCount = 0;
    std::size_t lastCableInCount = 0;
    bool lastCableBusy = false;
    HWND hwnd = nullptr;
    bool registered = false;
    // Declared last so ~CableManager joins its background thread before audio/flags tear down.
    CableManager cableManager;

    Object currentCableAddon() {
        std::vector<Endpoint> outputs;
        std::vector<Endpoint> inputs;
        const uint64_t devGen = audio.getCachedEndpoints(outputs, inputs);
        const bool busyNow = cableManager.isBusy();
        const bool requested = cableRefreshRequested.exchange(false, std::memory_order_acq_rel);

        if (requested || cachedCableAddon.isEmpty() ||
            devGen != lastCableDeviceGen ||
            outputs.size() != lastCableOutCount ||
            inputs.size() != lastCableInCount ||
            busyNow != lastCableBusy) {
            cachedCableAddon = convert(cableManager.statusJson(outputs, inputs)).toObject();
            lastCableDeviceGen = devGen;
            lastCableOutCount = outputs.size();
            lastCableInCount = inputs.size();
            lastCableBusy = busyNow;
        }
        return cachedCableAddon;
    }

public:
    explicit WindowsEngine(EngineOptions options = {})
        : audio(std::move(options)),
          cableManager([this] {
              audio.requestDeviceRefresh();
              cableRefreshRequested.store(true, std::memory_order_release);
          }) {
        if (qApp->arguments().mid(1) == QStringList{"--resume-saved-routes"}) audio.setPanicMute(false);
    }

    void attach(Desk& desk) {
        hwnd = reinterpret_cast<HWND>(desk.winId());
        SetPropW(hwnd,windowMarker,reinterpret_cast<HANDLE>(1));
        const BOOL dark = TRUE;
        const COLORREF basalt = RGB(0x24,0x23,0x20);
        DwmSetWindowAttribute(hwnd,DWMWA_USE_IMMERSIVE_DARK_MODE,&dark,sizeof(dark));
        DwmSetWindowAttribute(hwnd,DWMWA_CAPTION_COLOR,&basalt,sizeof(basalt));
        registered = RegisterHotKey(hwnd,hotkeyId,MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT,'M');
        qApp->installNativeEventFilter(this);
        QObject::connect(qApp,&QCoreApplication::aboutToQuit,qApp,[this] { audio.flushStateNow(); });
    }
    ~WindowsEngine() override {
        qApp->removeNativeEventFilter(this);
        if (registered) UnregisterHotKey(hwnd,hotkeyId);
    }
    bool nativeEventFilter(const QByteArray&, void* message, qintptr*) override {
        auto event = static_cast<MSG*>(message);
        if (event->hwnd != hwnd) return false;
        if (event->message == WM_ENDSESSION && event->wParam) audio.flushStateNow();
        if (event->message == WM_HOTKEY && event->wParam == hotkeyId && toggleMute) {
            toggleMute();
            return true;
        }
        if (reopenMessage && event->message == reopenMessage && reopen) {
            reopen();
            return true;
        }
        return false;
    }
    void visibility(bool visible) override { audio.setWindowVisible(visible); }
    Object state() override {
        auto s = convert(audio.getFullStateJson()).toObject();
        s["globalHotkeyActive"] = registered;
        s["cableAddon"] = currentCableAddon();
        return s;
    }
    Object meters() override { return convert(audio.getMetersJson()).toObject(); }
    void command(const Object& msg) override {
        const auto cmd = str(msg,"cmd");
        const auto id = str(msg,"id").toStdString();
        if (cmd == "addRoute") {
            RouteConfig r;
            auto kind = str(msg,"sourceKind");
            r.sourceKind = kind == "system" ? SourceKind::SystemAudio :
                kind == "capture" ? SourceKind::CaptureDevice : SourceKind::App;
            r.sourcePid = static_cast<DWORD>(msg["sourcePid"].toInteger());
            r.sourceExe = str(msg,"sourceExe").toStdWString();
            r.sourceIdentityKey = str(msg,"sourceIdentityKey").toStdWString();
            r.sourceName = str(msg,"sourceName").toStdWString();
            r.sourceEndpointId = str(msg,"sourceEndpointId").toStdWString();
            r.destEndpointId = str(msg,"destEndpointId").toStdWString();
            r.destName = str(msg,"destName").toStdWString();
            r.destChL = num(msg,"destChL");
            r.destChR = msg["destChR"].toInt(1);
            if (!r.destEndpointId.empty()) audio.addRoute(std::move(r));
        } else if (cmd == "updateRoute") {
            auto patch = QJsonDocument(msg["patch"].toObject()).toJson(QJsonDocument::Compact);
            audio.updateRoute(id,Json::parse(patch.toStdString()));
        } else if (cmd == "removeRoute") audio.removeRoute(id);
        else if (cmd == "clearAllRoutes") audio.clearAllRoutes();
        else if (cmd == "setPanicMute") audio.setPanicMute(flag(msg,"muted"));
        else if (cmd == "undo") audio.undo();
        else if (cmd == "clearClips") audio.clearClips();
        else if (cmd == "setRestoreOnLaunch") audio.setRestoreOnLaunch(flag(msg,"enabled"));
        else if (cmd == "unmuteAppInWindows") audio.unmuteAppInWindows(id);
        else if (cmd == "openAppVolumeSettings")
            ShellExecuteW(hwnd,L"open",L"ms-settings:apps-volume",nullptr,nullptr,SW_SHOWNORMAL);
        else if (cmd == "saveSnapshot") audio.saveSnapshot(num(msg,"slot"),str(msg,"name").toStdString());
        else if (cmd == "recallSnapshot") audio.recallSnapshot(num(msg,"slot"));
        else if (cmd == "clearSnapshot") audio.clearSnapshot(num(msg,"slot"));
        else if (cmd == "installCableAddon") {
            std::wstring err;
            cableManager.installBundledDriver(hwnd, flag(msg,"allowTestSigned"), err);
            cableRefreshRequested.store(true, std::memory_order_release);
        } else if (cmd == "uninstallCableAddon") {
            std::wstring err;
            cableManager.uninstallDriver(hwnd, err);
            cableRefreshRequested.store(true, std::memory_order_release);
        } else if (cmd == "configureCableAddon") {
            std::wstring note;
            cableManager.configureAddon(num(msg,"cableCount"), num(msg,"channelsPerCable"), note);
            cableRefreshRequested.store(true, std::memory_order_release);
        } else if (cmd == "refreshCableStatus") {
            audio.requestDeviceRefresh();
            cableRefreshRequested.store(true, std::memory_order_release);
        }
    }
};
// `PatchRibbon.exe --self-test <report.png>` checks a packaged build without
// touching anything the user has: it does not take the single-instance lock or
// signal a running copy, loads and saves no routes, opens no audio stream, and
// draws the window off screen. It writes the picture and `<report.png>.json`,
// and exits 0 only if every check passed.
int selfTest(int argc,char** argv) {
    QApplication::setStyle("Fusion");
    QApplication app(argc,argv);
    app.setApplicationName("Patch Ribbon");
    applyTheme();
    const QString picture = app.arguments().value(2);
    const QString appDir = QDir::toNativeSeparators(QCoreApplication::applicationDirPath());
    Object report;
    bool ok = true;
    const auto check = [&](const QString& name,bool passed,const QJsonValue& detail = {}) {
        report[name] = Object{{"ok",passed},{"detail",detail}};
        ok = ok && passed;
    };
    const auto modulePath = [](const wchar_t* name) {
        wchar_t path[MAX_PATH] = {};
        const HMODULE module = GetModuleHandleW(name);
        return module && GetModuleFileNameW(module,path,MAX_PATH) ? QString::fromWCharArray(path) : QString();
    };
    report["version"] = PATCH_RIBBON_VERSION;
    check("builtInStyle",QStyleFactory::keys().contains("Fusion",Qt::CaseInsensitive) &&
          modulePath(L"qmodernwindowsstyle.dll").isEmpty(),QStyleFactory::keys().join(","));
    check("platform",QGuiApplication::platformName() == "windows",QGuiApplication::platformName());
    Array qtModules;
    bool qtIsLocal = true;
    for (const wchar_t* name : {L"Qt6Core.dll",L"Qt6Gui.dll",L"Qt6Widgets.dll",L"Qt6Svg.dll"}) {
        const QString path = modulePath(name);
        qtModules.append(path);
        qtIsLocal = qtIsLocal && path.startsWith(appDir,Qt::CaseInsensitive);
    }
    check("qtLoadedFromAppFolder",qtIsLocal,qtModules);
    check("noNetworkLibrary",modulePath(L"Qt6Network.dll").isEmpty(),modulePath(L"Qt6Network.dll"));
    check("appIcon",!QPixmap(":/icon.png").isNull());
    check("svgImages",!QPixmap(":/down.svg").isNull() && !QIcon(":/recipe.svg").pixmap(32,32).isNull());

    int exitCode = 1;
    {
        WindowsEngine engine(EngineOptions{.persistState = false});
        Desk desk(engine,false);
        desk.setAttribute(Qt::WA_DontShowOnScreen);
        desk.show();
        QTimer::singleShot(1500,&app,[&] {
            const Object state = engine.state();
            check("outputsListed",!state["outputs"].toArray().isEmpty(),state["outputs"].toArray().size());
            check("noRoutesLoaded",state["routes"].toArray().isEmpty(),state["routes"].toArray().size());
            const QImage image = desk.grab().toImage();
            QSet<QRgb> colours;
            for (int y = 0; y < image.height(); y += 7)
                for (int x = 0; x < image.width(); x += 7) colours.insert(image.pixel(x,y));
            check("windowPainted",image.width() >= 840 && image.height() >= 540 && colours.size() >= 12,
                  QString("%1x%2, %3 colours sampled").arg(image.width()).arg(image.height()).arg(colours.size()));
            check("pictureSaved",!picture.isEmpty() && image.save(picture,"PNG"),picture);
            app.exit(0);
        });
        app.exec();
        exitCode = ok ? 0 : 1;
    }
    report["ok"] = ok;
    if (!picture.isEmpty()) {
        QFile out(picture + ".json");
        if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(report).toJson()) < 0) exitCode = 1;
    }
    return exitCode;
}
} // namespace

int main(int argc,char** argv) {
    if (argc >= 3 && std::string_view(argv[1]) == "--self-test") {
        const Apartment sta(COINIT_APARTMENTTHREADED);
        return selfTest(argc,argv);
    }
    Handle lock(CreateMutexW(nullptr,TRUE,L"Local\\PatchRibbonSingleInstance"));
    if (!lock) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            auto existing = FindWindowW(L"PatchRibbonVfdHost",nullptr);
            if (!existing) EnumWindows([](HWND h, LPARAM result) -> BOOL {
                if (!GetPropW(h,windowMarker)) return TRUE;
                *reinterpret_cast<HWND*>(result) = h;
                return FALSE;
            }, reinterpret_cast<LPARAM>(&existing));
            if (existing) {
                DWORD pid = 0;
                GetWindowThreadProcessId(existing,&pid);
                AllowSetForegroundWindow(pid);
                PostMessageW(existing,reopenMessage,0,0);
                break;
            }
            Sleep(100);
        }
        return 0;
    }
    const Apartment sta(COINIT_APARTMENTTHREADED);
    // Choosing the built-in style first means Qt never looks for the Windows
    // style plugin, which the package no longer ships.
    QApplication::setStyle("Fusion");
    QApplication app(argc,argv);
    app.setApplicationName("Patch Ribbon");
    app.setApplicationVersion(PATCH_RIBBON_VERSION);
    applyTheme();
    WindowsEngine engine;
    Desk desk(engine);
    engine.attach(desk);
    desk.show();
    return app.exec();
}
