#include "Desk.hpp"

#include <algorithm>
#include <memory>

namespace ribbon {
namespace {
void clearLayout(QLayout* layout) {
    while (auto item = layout->takeAt(0)) {
        if (auto w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
}

bool isSignedStatus(const QString& status) {
    return status == "signed_notarized" || status == "signed_whql" || status == "signed_dev";
}

QString cableFormatText(const Object& c, bool requireRate) {
    QStringList parts;
    const int hz = num(c, "sampleRate");
    if (hz > 0) parts << (QString::number(hz / 1000.0, 'f', 1) + QStringLiteral(" kHz"));
    else if (requireRate) parts << QStringLiteral("48.0 kHz");

    const int bits = num(c, "bitDepth");
    const QString fmt = str(c, "format");
    if (bits > 0) {
        const bool isFloat = (c.contains("isFloat") && flag(c, "isFloat")) ||
            fmt.contains("float", Qt::CaseInsensitive) ||
            (bits == 32 && !c.contains("isFloat") && !fmt.contains("int", Qt::CaseInsensitive) && !fmt.contains("pcm", Qt::CaseInsensitive));
        parts << (isFloat ? QString("%1-bit float").arg(bits) : QString("%1-bit").arg(bits));
    } else if (!fmt.isEmpty()) {
        parts << fmt;
    }

    const int ch = num(c, "channels");
    if (ch > 0 || requireRate) parts << QString("%1ch").arg(std::max(1, ch));
    return parts.join(QStringLiteral(" \u00b7 "));
}

struct CableDialogCache {
    bool initialized = false;
    bool installed = false;
    int cableCount = 0;
    int channelsPerCable = 0;
    int maxCables = 0;
    Array lastPatchRibbon;
    Array lastThirdParty;
};
} // namespace

void Desk::cables() {
    send("refreshCableStatus");

    auto d = new QDialog(this);
    d->setWindowTitle("Patch Ribbon Cable Add-on");
    d->setMinimumWidth(540);
    d->resize(560, 620);

    auto root = stack(d, 20, 12);
    root->addWidget(label("Patch Ribbon Cable Add-on", "heading"));
    auto subtitle = label(
        "Optional virtual audio cables built for Patch Ribbon \u2014 install if you want to route "
        "apps or mics into Discord, OBS, Zoom, or DAWs. Leave uninstalled if you only route "
        "to hardware or prefer another cable.",
        "hint");
    subtitle->setWordWrap(true);
    root->addWidget(subtitle);

    auto scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setMinimumHeight(300);
    auto body = new QWidget;
    auto content = stack(body, 0, 10);
    scroll->setWidget(body);
    root->addWidget(scroll, 1);

    // Status tile
    auto statusTile = panel("tile");
    auto statusLayout = stack(statusTile, 12, 6);
    auto statusHeader = row(nullptr, 0, 8);
    auto badge = label("", "aqua");
    auto versionLabel = label("", "metric");
    statusHeader->addWidget(badge);
    statusHeader->addWidget(versionLabel);
    statusHeader->addStretch();
    statusLayout->addLayout(statusHeader);
    auto statusMsg = label("", "strong");
    statusMsg->setWordWrap(true);
    statusLayout->addWidget(statusMsg);
    auto hintMsg = label("", "hint");
    hintMsg->setWordWrap(true);
    statusLayout->addWidget(hintMsg);
    auto errMsg = label("", "alert");
    errMsg->setWordWrap(true);
    statusLayout->addWidget(errMsg);
    content->addWidget(statusTile);

    // Signed/bundled configuration & controls
    auto configTile = panel("tile");
    auto configLayout = stack(configTile, 12, 8);
    configLayout->addWidget(label("CONFIGURATION & CONTROLS", "kicker"));
    auto pickersRow = row(nullptr, 0, 10);
    auto countLabel = label("Cables:", "hint");
    auto countBox = new QComboBox;
    countBox->setAccessibleName("Cable count");
    countBox->setToolTip("Number of Patch Ribbon virtual cables");
    auto channelsLabel = label("Channels:", "hint");
    auto channelsBox = new QComboBox;
    channelsBox->setAccessibleName("Channels per cable");
    channelsBox->setToolTip("Channels per Patch Ribbon virtual cable");
    channelsBox->addItem("2ch Stereo", 2);
    channelsBox->addItem("8ch Multichannel", 8);
    pickersRow->addWidget(countLabel);
    pickersRow->addWidget(countBox, 1);
    pickersRow->addWidget(channelsLabel);
    pickersRow->addWidget(channelsBox, 1);
    configLayout->addLayout(pickersRow);

    auto ctrlBtns = row(nullptr, 0, 8);
    auto primaryBtn = button("Install Patch Ribbon Cable", "Install Patch Ribbon Cable", [] {}, "primary");
    auto uninstallBtn = button("Uninstall Cable Add-on", "Uninstall Cable Add-on", [this] {
        send("uninstallCableAddon");
    }, "danger");
    ctrlBtns->addWidget(primaryBtn);
    ctrlBtns->addWidget(uninstallBtn);
    ctrlBtns->addStretch();
    configLayout->addLayout(ctrlBtns);
    content->addWidget(configTile);

    QObject::connect(primaryBtn, &QPushButton::clicked, d, [this, primaryBtn, countBox, channelsBox] {
        const int count = std::max(1, countBox->currentData().toInt());
        const int ch = channelsBox->currentData().toInt() == 8 ? 8 : 2;
        const bool isInstalled = primaryBtn->property("installed").toBool();
        send(isInstalled ? "configureCableAddon" : "installCableAddon",
             {{"cableCount", count}, {"channelsPerCable", ch}});
    });

    // Windows unsigned / not bundled info tile
    auto infoTile = panel("tile");
    auto infoLayout = stack(infoTile, 12, 6);
    infoLayout->addWidget(label("WINDOWS DRIVER SIGNING", "kicker"));
    auto infoMsg = label(
        "Patch Ribbon Cable for Windows is ready in source (drivers/windows/PatchRibbonCable), "
        "and requires Microsoft WHQL / Attestation signing to load on Secure-Boot Windows 11. "
        "In the meantime, Patch Ribbon works seamlessly with VB-CABLE or any installed virtual audio cable below.",
        "hint");
    infoMsg->setWordWrap(true);
    infoLayout->addWidget(infoMsg);
    content->addWidget(infoTile);

    // Active Patch Ribbon Cables list
    auto prHeader = label("ACTIVE PATCH RIBBON CABLES", "kicker");
    content->addWidget(prHeader);
    auto prContainer = new QWidget;
    auto prLayout = stack(prContainer, 0, 6);
    content->addWidget(prContainer);

    // Detected Third-Party Virtual Cables list
    auto tpHeader = label("DETECTED THIRD-PARTY VIRTUAL CABLES", "kicker");
    content->addWidget(tpHeader);
    auto tpContainer = new QWidget;
    auto tpLayout = stack(tpContainer, 0, 6);
    content->addWidget(tpContainer);

    content->addStretch();

    // Footer
    auto footer = row(nullptr, 0, 8);
    auto refreshBtn = button("Refresh", "Refresh Status", [this] {
        send("refreshCableStatus");
    });
    footer->addWidget(refreshBtn);
    footer->addStretch();
    footer->addWidget(button("Done", "Close Patch Cables", [d] { d->accept(); }, "primary"));
    root->addLayout(footer);

    auto cache = std::make_shared<CableDialogCache>();
    cableDialog = d;
    syncCableDialog = [this, d, cache, badge, versionLabel, statusMsg, hintMsg, errMsg,
                       configTile, countLabel, countBox, channelsLabel, channelsBox,
                       primaryBtn, uninstallBtn, infoTile, prHeader, prContainer, prLayout,
                       tpHeader, tpContainer, tpLayout, refreshBtn] {
        Q_UNUSED(d);
        const Object addon = state["cableAddon"].toObject();
        const bool hasAddon = !addon.isEmpty();

        Array patchCables = addon["patchRibbonCables"].toArray();
        Array thirdParty = addon["thirdPartyCables"].toArray();
        if (!hasAddon) {
            for (QJsonValue v : state["outputs"].toArray()) {
                const auto ep = v.toObject();
                if (isPatchCable(ep)) {
                    patchCables.append(Object{
                        {"id", ep["id"]},
                        {"name", ep["name"]},
                        {"playbackId", ep["id"]},
                        {"channels", ep["channels"]},
                        {"sampleRate", ep["sampleRate"]},
                        {"online", true}
                    });
                } else if (flag(ep, "isVirtual")) {
                    thirdParty.append(Object{
                        {"name", ep["name"]},
                        {"playbackId", ep["id"]},
                        {"channels", ep["channels"]},
                        {"healthy", true},
                        {"warning", QString()}
                    });
                }
            }
        }

        const QString platform = str(addon, "platform");
        const QString signing = str(addon, "signingStatus");
        const QString version = str(addon, "version");
        const bool bundled = flag(addon, "bundledAvailable");
        const bool installed = hasAddon ? flag(addon, "installed") : !patchCables.isEmpty();
        const bool active = hasAddon ? flag(addon, "active") : !patchCables.isEmpty();
        const bool busy = flag(addon, "busy");
        const int maxCables = std::max(1, num(addon, "maxCables"));
        const int cableCount = std::max(1, num(addon, "cableCount"));
        const int chPerCable = num(addon, "channelsPerCable") == 8 ? 8 : 2;
        const bool signedBundle = bundled && isSignedStatus(signing);
        const bool configurable = platform == "macos";
        const bool showWindowsInfo = platform == "windows" &&
            (signing == "unsigned_source_only" || signing == "not_bundled");

        // Status tile
        if (busy) {
            badge->setText("\u25cb WORKING\u2026");
            badge->setObjectName("alert");
        } else if (active) {
            badge->setText("\u25cf ACTIVE");
            badge->setObjectName("aqua");
        } else if (installed) {
            badge->setText("\u25cf INSTALLED");
            badge->setObjectName("aqua");
        } else {
            badge->setText("\u25cb OPTIONAL \u00b7 NOT INSTALLED");
            badge->setObjectName("metric");
        }
        badge->style()->unpolish(badge);
        badge->style()->polish(badge);

        versionLabel->setVisible(!version.isEmpty());
        versionLabel->setText(version.isEmpty() ? QString() : ("v" + version));

        QString text = str(addon, "statusText");
        if (text.isEmpty()) {
            text = active ? QStringLiteral("Patch Ribbon virtual cable is active and ready.")
                : installed ? QStringLiteral("Patch Ribbon Cable is installed.")
                : hasAddon ? QStringLiteral("Optional Patch Ribbon Cable add-on is not installed.")
                : QStringLiteral("Cable add-on status is not reported by this engine build.");
        }
        statusMsg->setText(text);

        const QString hint = str(addon, "actionHint");
        hintMsg->setVisible(!hint.isEmpty());
        hintMsg->setText(hint);

        const QString lastErr = str(addon, "lastError");
        errMsg->setVisible(!lastErr.isEmpty());
        errMsg->setText(lastErr);

        // Configuration & Controls
        configTile->setVisible(signedBundle || installed);
        const bool showPickers = signedBundle && configurable;
        countLabel->setVisible(showPickers);
        countBox->setVisible(showPickers);
        channelsLabel->setVisible(showPickers);
        channelsBox->setVisible(showPickers);

        if (showPickers) {
            const bool needRefreshPickers = !cache->initialized ||
                cache->installed != installed ||
                cache->cableCount != cableCount ||
                cache->channelsPerCable != chPerCable ||
                cache->maxCables != maxCables;
            if (needRefreshPickers) {
                if (!countBox->view()->isVisible()) {
                    QSignalBlocker guard(countBox);
                    countBox->clear();
                    const int upper = std::max(1, maxCables);
                    for (int n = 1; n <= upper; ++n) {
                        countBox->addItem(n == 1 ? QStringLiteral("1 cable") : QString("%1 cables").arg(n), n);
                    }
                    const int idx = countBox->findData(std::clamp(cableCount, 1, upper));
                    countBox->setCurrentIndex(idx >= 0 ? idx : 0);
                }
                if (!channelsBox->view()->isVisible()) {
                    QSignalBlocker guard(channelsBox);
                    const int idx = channelsBox->findData(chPerCable);
                    channelsBox->setCurrentIndex(idx >= 0 ? idx : 0);
                }
            }
            countBox->setEnabled(!busy);
            channelsBox->setEnabled(!busy);
        }

        primaryBtn->setProperty("installed", installed);
        const bool showPrimary = signedBundle && (!installed || configurable);
        primaryBtn->setVisible(showPrimary);
        if (busy) {
            primaryBtn->setText("Working...");
            primaryBtn->setEnabled(false);
        } else if (!installed) {
            primaryBtn->setText("Install Patch Ribbon Cable");
            primaryBtn->setAccessibleName("Install Patch Ribbon Cable");
            primaryBtn->setEnabled(true);
        } else {
            primaryBtn->setText("Apply Configuration");
            primaryBtn->setAccessibleName("Apply Configuration");
            primaryBtn->setEnabled(true);
        }

        uninstallBtn->setVisible(installed);
        uninstallBtn->setEnabled(!busy);
        uninstallBtn->setText(busy ? "Working..." : "Uninstall Cable Add-on");
        refreshBtn->setEnabled(!busy);

        // Windows signing info tile
        infoTile->setVisible(showWindowsInfo);

        // Active Patch Ribbon Cables list
        prHeader->setVisible(!patchCables.isEmpty());
        prContainer->setVisible(!patchCables.isEmpty());
        if (!cache->initialized || cache->lastPatchRibbon != patchCables) {
            clearLayout(prLayout);
            for (QJsonValue v : patchCables) {
                const auto c = v.toObject();
                const bool online = c.contains("online") ? flag(c, "online") : true;
                auto tile = panel("tile");
                auto lay = stack(tile, 10, 4);
                auto top = row(nullptr, 0, 8);
                auto dot = label(online ? QStringLiteral("\u25cf") : QStringLiteral("\u25cb"),
                                 online ? "aqua" : "alert");
                dot->setFixedWidth(14);
                top->addWidget(dot);
                auto cableTitle = label(str(c, "name"), "strong");
                cableTitle->setWordWrap(true);
                top->addWidget(cableTitle, 1);
                top->addWidget(label(cableFormatText(c, true), "metric"));
                lay->addLayout(top);
                auto guide = label(
                    "Route to this output in Patch Ribbon \u2192 select as Microphone in Discord / OBS / Zoom",
                    "hint");
                guide->setWordWrap(true);
                lay->addWidget(guide);
                prLayout->addWidget(tile);
            }
            cache->lastPatchRibbon = patchCables;
        }

        // Detected Third-Party Virtual Cables list
        tpHeader->setVisible(!thirdParty.isEmpty());
        tpContainer->setVisible(!thirdParty.isEmpty());
        if (!cache->initialized || cache->lastThirdParty != thirdParty) {
            clearLayout(tpLayout);
            for (QJsonValue v : thirdParty) {
                const auto c = v.toObject();
                const QString warn = str(c, "warning");
                const bool healthy = (!c.contains("healthy") || flag(c, "healthy")) && warn.isEmpty();
                auto tile = panel("tile");
                auto lay = stack(tile, 10, 4);
                auto top = row(nullptr, 0, 8);
                auto dot = label(healthy ? QStringLiteral("\u25cf") : QStringLiteral("\u25b2"),
                                 healthy ? "aqua" : "alert");
                dot->setFixedWidth(14);
                top->addWidget(dot);
                auto cableTitle = label(str(c, "name"), "strong");
                cableTitle->setWordWrap(true);
                top->addWidget(cableTitle, 1);
                const QString meta = cableFormatText(c, false);
                if (!meta.isEmpty()) top->addWidget(label(meta, "metric"));
                lay->addLayout(top);
                if (!warn.isEmpty()) {
                    auto warnLabel = label(warn, "alert");
                    warnLabel->setWordWrap(true);
                    lay->addWidget(warnLabel);
                }
                tpLayout->addWidget(tile);
            }
            cache->lastThirdParty = thirdParty;
        }

        cache->initialized = true;
        cache->installed = installed;
        cache->cableCount = cableCount;
        cache->channelsPerCable = chPerCable;
        cache->maxCables = maxCables;
    };

    QObject::connect(d, &QObject::destroyed, this, [this, d] {
        if (!cableDialog || cableDialog == d) syncCableDialog = {};
    });

    syncCableDialog();
    showEditor(d);
}
} // namespace ribbon
