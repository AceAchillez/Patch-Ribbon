#include "Desk.hpp"
#include <cmath>

namespace ribbon {
Object lookup(const Array& items, const QString& id) {
    for (QJsonValue v : items) if (v["id"].toString() == id) return v.toObject();
    return {};
}

QString sourceKey(const Object& s) {
    if (s["sourceKind"] == "system") return "system";
    if (s["sourceKind"] == "capture") return "input:" + str(s,"sourceEndpointId");
    auto key = str(s,"sourceIdentityKey");
    return key.isEmpty() ? "pid:" + QString::number(num(s,"sourcePid")) : "app:" + key;
}

bool matchesSource(const Object& src, const Object& route) {
    if (src["sourceKind"]!=route["sourceKind"]) return false;
    if (src["sourceKind"]=="system") return true;
    if (src["sourceKind"]=="capture") return src["sourceEndpointId"]==route["sourceEndpointId"];
    return (!str(route,"sourceIdentityKey").isEmpty() && src["sourceIdentityKey"]==route["sourceIdentityKey"]) ||
           (num(route,"sourcePid")>0 && src["sourcePid"]==route["sourcePid"]);
}

// Source metadata is for display. Only the explicit routing fields in Desk::add
// cross the command boundary.
QList<Object> sources(const Object& state, bool offline) {
    QList<Object> all{{{"sourceKind","system"},{"sourceName","System Audio (All Apps)"}}};
    for (QJsonValue a : state["apps"].toArray()) {
        auto src = a.toObject();
        for (const auto& key : {"pid","exe","identityKey","name"}) {
            QString name(key);
            name[0] = name[0].toUpper();
            src["source" + name] = a[key];
        }
        src["sourceKind"] = "app";
        all.append(src);
    }
    for (QJsonValue i : state["inputs"].toArray()) {
        auto src = i.toObject();
        src["sourceKind"] = "capture";
        src["sourceName"] = i["name"];
        src["sourceEndpointId"] = i["id"];
        all.append(src);
    }
    if (offline) {
        for (QJsonValue r : state["routes"].toArray()) {
            Object src = r.toObject();
            if (std::any_of(all.cbegin(),all.cend(),[&](const Object& s){
                return matchesSource(s,src) || sourceKey(s)==sourceKey(src);
            })) continue;
            src["offline"] = true;
            all.append(src);
        }
    }
    return all;
}

Object destination(const Array& outputs, QString choice, QString original) {
    auto found = lookup(outputs, choice);
    if (!found.isEmpty()) return found;
#ifdef Q_OS_MACOS
    if (!choice.isEmpty()) return {}; // Don't redirect a missing explicit choice.
    if (!original.isEmpty()) {
        for (bool virt : {true,false})
            for (QJsonValue o : outputs)
                if (o["id"] != original && (!virt || o["isVirtual"].toBool())) return o.toObject();
    }
#else
    Q_UNUSED(original);
#endif
    for (QJsonValue o : outputs) if (o["isDefault"].toBool()) return o.toObject();
    return outputs.isEmpty() ? Object{} : outputs.first().toObject();
}

bool isPatchCable(const Object& endpoint) {
    return flag(endpoint, "isPatchRibbonCable");
}

QString endpointBadge(const Object& endpoint, bool bracketed) {
    if (isPatchCable(endpoint))
        return bracketed ? QStringLiteral(" [PATCH CABLE]") : QStringLiteral(" \u00b7 PATCH CABLE");
    if (flag(endpoint, "isVirtual"))
        return bracketed ? QStringLiteral(" [VIRTUAL]") : QStringLiteral(" \u00b7 VIRTUAL");
    return {};
}

Object preferredVirtualCable(const Array& outputs) {
    for (QJsonValue o : outputs)
        if (isPatchCable(o.toObject())) return o.toObject();
    for (QJsonValue o : outputs)
        if (flag(o.toObject(), "isVirtual")) return o.toObject();
    return {};
}

QString statusText(const Object& r) {
    const auto s = str(r,"state");
    if (s == "running") return rate(num(r,"sampleRate")) + " · ~" + QString::number(qRound(r["latencyMs"].toDouble())) + "ms";
    if (s == "no_signal") return "LIVE · NO SIGNAL";
    if (s == "muted") return flag(r,"feedbackBlocked") ? "FEEDBACK BLOCKED" :
        flag(r,"autoMutedForSafety") ? "SAFE MUTED" : "MUTED";
    if (s == "solo_suppressed") return "SOLO DIMMED";
    if (s == "waiting_app") return "WAITING FOR APP";
    if (s == "waiting_output") return r["sourceState"] == "waiting_output" ? "INPUT OFFLINE" : "OUTPUT OFFLINE";
    if (s == "channel_unavailable") return "CH UNAVAILABLE";
    if (s == "retrying") return "RETRYING…";
    if (s == "error") return "FAULT";
    return flag(r,"enabled") ? "CONNECTING…" : "PAUSED";
}

QColor tone(const Object& r) {
    auto s = str(r,"state");
    if (s == "error" || flag(r,"clipped")) return QColor("#ff5a4e");
    if (s == "running" || s == "no_signal") return QColor("#85ced1");
    return QColor("#f5c259");
}

QPushButton* button(QString text, QString tip, Action click, QString style) {
    auto b = new QPushButton(text);
    b->setToolTip(tip);
    b->setAccessibleName(tip);
    b->setObjectName(style);
    b->setCursor(Qt::PointingHandCursor);
    b->setAutoDefault(false);
    b->setFocusPolicy(Qt::StrongFocus);
    QObject::connect(b, &QPushButton::clicked, b, std::move(click));
    return b;
}

QLabel* label(QString text, QString style) {
    auto l = new QLabel;
    l->setTextFormat(Qt::PlainText);
    l->setText(text);
    l->setObjectName(style);
    l->setMinimumWidth(0);
    return l;
}

class Picker final : public QComboBox {
    void wheelEvent(QWheelEvent* e) override { e->ignore(); }
};
QComboBox* picker(QString name, std::function<void(QString)> select) {
    auto p = new Picker;
    p->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    p->setMinimumWidth(60);
    p->setAccessibleName(name);
    p->setToolTip(name);
    p->setMaxVisibleItems(18);
    QObject::connect(p, &QComboBox::activated, p, [p,select](int i) {
        const auto key = p->itemData(i).toString();
        if (!key.isEmpty()) select(key);
    });
    return p;
}

void fill(QComboBox* box, const Options& values, QString selected) {
    // Preserve an open popup and keyboard position during telemetry refreshes.
    if (box->view()->isVisible()) return;
    QSignalBlocker blocker(box);
    int i = 0;
    for (const auto& [key,text] : values) {
        if (i >= box->count()) box->addItem(text,key);
        if (box->itemData(i) != key) box->setItemData(i,key);
        if (box->itemText(i) != text) box->setItemText(i,text);
        ++i;
    }
    while (box->count() > i) box->removeItem(i);
    box->setCurrentIndex(box->findData(selected));
    box->setToolTip(box->accessibleName() + " · " + box->currentText());
}

QHBoxLayout* row(QWidget* parent, int margin, int gap) {
    auto l = new QHBoxLayout(parent);
    l->setContentsMargins(margin,margin,margin,margin);
    l->setSpacing(gap);
    return l;
}
QVBoxLayout* stack(QWidget* parent, int margin, int gap) {
    auto l = new QVBoxLayout(parent);
    l->setContentsMargins(margin,margin,margin,margin);
    l->setSpacing(gap);
    return l;
}
QFrame* panel(QString style) {
    auto f = new QFrame;
    f->setObjectName(style);
    return f;
}
void highlight(QWidget* item, bool on) {
    if (item->property("active").toBool() == on) return;
    item->setProperty("active",on);
    item->style()->unpolish(item);
    item->style()->polish(item);
    item->update();
}

void applyTheme() {
    qApp->setStyle("Fusion");
    auto font = qApp->font();
    font.setPixelSize(13);
    qApp->setFont(font);
    auto pal = qApp->palette();
    pal.setColor(QPalette::Window,QColor("#171615"));
    pal.setColor(QPalette::Base,QColor("#11100f"));
    pal.setColor(QPalette::WindowText,QColor("#f3f0ea"));
    pal.setColor(QPalette::Text,QColor("#f3f0ea"));
    pal.setColor(QPalette::Button,QColor("#242320"));
    pal.setColor(QPalette::ButtonText,QColor("#f3f0ea"));
    pal.setColor(QPalette::Highlight,QColor("#85ced1"));
    pal.setColor(QPalette::HighlightedText,QColor("#141717"));
    qApp->setPalette(pal);
    qApp->setWindowIcon(QIcon(":/icon.png"));
    QString theme=QStringLiteral(R"(
        QLabel {color:#f3f0ea;background:transparent}
        QDialog, QMenu, QToolTip {background:#242320;color:#f3f0ea}
        QToolTip {border:1px solid #4a473f;padding:5px}
        QMenu::item:selected {color:#141717;background:#85ced1}
        #rail,#bar,#footer {background:#242320;border:1px solid #35332d}
        #panel,#strip {background:#242320;border:1px solid #35332d;border-radius:11px}
        #strip[active="true"] {border-color:#598184}
        #well,#live {background:#11100f;border:1px solid #35332d;border-radius:7px}
        #tile {background:#1b1a18;border:1px solid #35332d;border-radius:7px}
        #heading {font-size:15px;font-weight:bold}
        #strong {font-weight:bold}
        #hint {color:#bab5ab;font-size:12px}
        #kicker {color:#a7a297;font-weight:bold;font-size:11px;letter-spacing:1px}
        #aqua,#live,#metric,#alert {font-family:"Cascadia Mono","Menlo","Consolas",monospace;font-size:11px}
        #aqua,#live {color:#85ced1}
        #live {padding:7px}
        #alert {color:#f5c259}
        #metric {color:#bab5ab}
        QPushButton {background:#1b1a18;color:#bab5ab;border:1px solid #4a473f;border-radius:6px;
            font-size:12px;font-weight:600;padding:5px 9px;min-height:16px}
        QPushButton:hover {background:#33312c;color:#f3f0ea}
        QPushButton#compact {padding:4px 6px;font-size:11px}
        QPushButton#scene {padding:4px 3px;font-size:11px}
        QPushButton[active="true"],QPushButton#scene[populated="true"] {border-color:#598184;color:#85ced1;background:#2d3d3c}
        QPushButton#mode[active="true"], QPushButton#scene[active="true"],QPushButton#primary {
            background:#85ced1;color:#141717;border-color:#85ced1}
        QPushButton#primary:hover {background:#a0e2e5}
        QPushButton#mute[active="true"] {color:#f5c259;border-color:#ad8548;background:#453924}
        QPushButton#danger {color:#ff786f;border-color:#9a473e}
        QPushButton#recipe {text-align:left;padding:12px;background:#1b1a18;color:#f3f0ea;border-radius:9px}
        QPushButton#recipe:hover {border-color:#85ced1}
        QPushButton:disabled,QPushButton#primary:disabled,QPushButton#recipe:disabled {background:#211f1c;color:#989389;border-color:#35332d}
        QLineEdit,QComboBox {background:#11100f;border:1px solid #4a473f;border-radius:6px;padding:5px 7px;
            min-height:18px;color:#f3f0ea;font-size:12px}
        QComboBox::drop-down {border:0;width:20px}
        QComboBox::down-arrow {image:url(:/down.svg);width:12px;height:12px}
        QComboBox QAbstractItemView {background:#242320;color:#f3f0ea;selection-background-color:#85ced1;selection-color:#141717}
        QPushButton:focus,QLineEdit:focus,QComboBox:focus,QSlider:focus {border:1px solid #a0e2e5}
        QSlider::groove:horizontal {background:#11100f;border:1px solid #35332d;height:5px;border-radius:3px}
        QSlider::handle:horizontal {background:#f3f0ea;border:2px solid #35332d;width:12px;margin:-7px 0;border-radius:4px}
        QScrollArea,QListWidget {background:transparent;border:none}
        QScrollBar:vertical,QScrollBar:horizontal {background:#1b1a18;border:none}
        QScrollBar:vertical {width:9px}
        QScrollBar:horizontal {height:9px}
        QScrollBar::handle {background:#565248;border-radius:4px;min-height:24px;min-width:24px}
        QScrollBar::add-line,QScrollBar::sub-line {height:0;width:0}
        QScrollBar::add-page,QScrollBar::sub-page {background:transparent}
        QTableView {gridline-color:#35332d;border:1px solid #35332d;selection-background-color:#263536}
        QHeaderView::section {background:#11100f;color:#f3f0ea;border:1px solid #35332d;padding:4px;font-weight:600}
    )");
#ifdef Q_OS_MACOS
    theme.replace("Cascadia Mono","Menlo");
#endif
    qApp->setStyleSheet(theme);
}
} // namespace ribbon
