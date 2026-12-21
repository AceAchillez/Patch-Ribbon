#include "Desk.hpp"

namespace ribbon {
namespace {
#ifdef Q_OS_MACOS
constexpr bool mac=true;
#else
constexpr bool mac=false;
#endif
QIcon trayGlyph(bool muted) {
    QIcon glyph;
    for (int size : {16,18,22,32,36,44,64}) {
        QPixmap pix(size,size);
        pix.fill(Qt::transparent);
        QPainter p(&pix);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(size/16.,size/16.);
        if (!mac) {
            p.setBrush(QColor("#171615"));
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(0,0,16,16),3,3);
        }
        p.setPen(QPen(mac ? QColor(Qt::black) : QColor(muted ? "#f5c259" : "#85ced1"),
                      1.6,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
        if (muted) p.drawLine(3,14,13,2);
        else p.drawLine(2,8,6,8);
        p.drawPolyline(QPolygonF{{6,8},{10,4},{14,4}});
        p.drawPolyline(QPolygonF{{6,8},{10,12},{14,12}});
        if (muted) p.drawLine(2,8,4,8);
        p.end();
        glyph.addPixmap(pix);
    }
    glyph.setIsMask(mac);
    return glyph;
}
QString elide(QLabel* l,QString text,int width) {
    l->setToolTip(text);
    return l->fontMetrics().elidedText(text,Qt::ElideRight,width);
}
}

Desk::Desk(Engine& backend,bool withTray) : engine(backend) {
    setWindowTitle("Patch Ribbon");
    setMinimumSize(840,540);
    setAcceptDrops(true);
    auto frame = stack(this,0,0);
    auto header = panel("bar");
    auto tools = row(header,9,8);
    auto logo = label("");
    logo->setPixmap(windowIcon().pixmap(30,30));
    tools->addWidget(logo);
    brand = label("");
    brand->setTextFormat(Qt::RichText);
    brand->setText("<b style='font-size:15px'>Patch Ribbon</b><br><span style='font-size:10px;color:#85ced1;letter-spacing:1px'>AUDIO PATCHBAY</span>");
    tools->addWidget(brand);
    auto modes = panel("well");
    auto tabs = row(modes,3,2);
    tabs->addWidget(simple=button("☷  Simple","Simple view",[this]{setPage(false);},"mode"));
    tabs->addWidget(matrix=button("⊞  Matrix","Matrix view",[this]{setPage(true);},"mode"));
    tools->addWidget(modes);
    auto bank = panel("well");
    auto keys = row(bank,3,4);
    keys->addWidget(label("SCENES","kicker"));
    for (int i=1;i<=6;++i) {
        auto b=button(QString::number(i),"Scene "+QString::number(i),[this,i] {
            scene(i,QApplication::keyboardModifiers().testFlag(Qt::ShiftModifier));
        },"scene");
        b->setMinimumWidth(23);
        b->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(b,&QWidget::customContextMenuRequested,this,[this,i]{scene(i,true);});
        keys->addWidget(b);
        scenes.append(b);
    }
    save=button("▣","Save current routes to a scene slot",[this] {
        const int active=num(state,"activeSceneSlot");
        if (active>=1 && active<=6) { scene(active,true); return; }
        for (QJsonValue s : state["snapshots"].toArray())
            if (!s["populated"].toBool()) { scene(s["slot"].toInt(),true); return; }
        scene(1,true);
    },"compact");
    keys->addWidget(save);
    tools->addWidget(bank);
    tools->addStretch();
    tools->addWidget(undo=button("↶  Undo","Undo",[this]{send("undo");}));
    tools->addWidget(live=label("","live"));
    engine.toggleMute=[this]{ send("setPanicMute",{{"muted",!flag(state,"panicMute")}}); };
    engine.reopen=[this]{open();};
    tools->addWidget(mute=button("SAFE MUTE","Toggle Safe Mute for all outputs",engine.toggleMute,"mute"));
    tools->addWidget(cablesBtn=button("\u25cb Cables","Patch Cables Add-on",[this]{cables();}));
    tools->addWidget(button("⚙","Settings and Quit",[this]{settings();}));
    frame->addWidget(header);
    frame->addWidget(warning=label("","alert"));
    warning->hide();
    auto work=row(nullptr,0,0);
    work->addWidget(rail=new Rail(*this));
    pages=new QStackedWidget;
    work->addWidget(pages,1);
    frame->addLayout(work,1);
    setupSimple();
    grid=new Matrix(*this);
    pages->addWidget(grid);
    toastBar=panel("tile");
    auto notification=row(toastBar,5);
    notification->addWidget(toast=label("","hint"),1);
    notification->addWidget(button("Undo","Undo last operation",[this]{ send("undo"); }));
    frame->addWidget(toastBar);
    toastBar->hide();
    toastTimer.setSingleShot(true);
    connect(&toastTimer,&QTimer::timeout,toastBar,&QWidget::hide);
    auto footer=panel("footer");
    auto bottom=row(footer,9,12);
    bottom->addWidget(trace=label("","aqua"),1);
    trace->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    bottom->addWidget(health=label("","metric"));
    bottom->addWidget(clips=button("Clear Clips","Clear all clips",[this]{send("clearClips");},"danger"));
    frame->addWidget(footer);
    qApp->installEventFilter(this);
    if (withTray) setupTray();
    connect(&inventory,&QTimer::timeout,this,[this] {
        engine.tick(showing);
        if (showing || !state["routes"].toArray().isEmpty()) refresh();
    });
    connect(&animation,&QTimer::timeout,this,&Desk::paintLevels);
    inventory.start(mac ? 1000 : 400);
    resize(1280,820);
    highlight(simple,true);
}

Desk::~Desk() {
    qApp->removeEventFilter(this);
    engine.reopen={};
    engine.toggleMute={};
    syncCableDialog={};
    if (cableDialog) {
        cableDialog->disconnect(this);
        delete cableDialog;
    }
    if (dialog) {
        dialog->disconnect(this);
        delete dialog;
    }
    if (tray) tray->hide();
    // Finish native hide events and model teardown before member caches expire.
    hide();
    delete pages;
}

void Desk::setupTray() {
    qApp->setQuitOnLastWindowClosed(false);
    auto menu=new QMenu(this);
    menu->addAction("Open Patch Ribbon",this,&Desk::open);
    trayMute=menu->addAction("Safe Mute",this,[this]{engine.toggleMute();});
    menu->addSeparator();
    menu->addAction("Quit Patch Ribbon",qApp,[]{ QCoreApplication::exit(0); });
    tray=new QSystemTrayIcon(trayGlyph(false),this);
    tray->setContextMenu(menu);
    connect(tray,&QSystemTrayIcon::activated,this,[this](QSystemTrayIcon::ActivationReason why) {
        if (why==QSystemTrayIcon::DoubleClick || (!mac && why==QSystemTrayIcon::Trigger)) open();
    });
    tray->show();
    connect(qApp,&QGuiApplication::applicationStateChanged,this,[this]{updateVisibility();});
}

void Desk::updateVisibility() {
    bool now=isVisible() && !isMinimized() && (!mac || qApp->applicationState()!=Qt::ApplicationHidden);
    if (showing==now) return;
    showing=now;
    engine.visibility(showing);
    if (!now) { animation.stop(); return; }
    engine.tick(true);
    state=engine.state();
    render();
}
void Desk::showEvent(QShowEvent* e) { QWidget::showEvent(e); updateVisibility(); }
void Desk::hideEvent(QHideEvent* e) {
    QWidget::hideEvent(e);
    if (isHidden() && dialog) dialog->hide();
    updateVisibility();
}
void Desk::changeEvent(QEvent* e) {
    QWidget::changeEvent(e);
    if (e->type()==QEvent::WindowStateChange) updateVisibility();
}
void Desk::closeEvent(QCloseEvent* e) {
    if (!tray || !QSystemTrayIcon::isSystemTrayAvailable()) {
        e->accept();
        QCoreApplication::exit(0);
        return;
    }
    e->ignore();
    hide();
    if (!notified && !mac) {
        notified=true;
        tray->showMessage("Patch Ribbon is still routing","Click the tray icon to reopen, or right-click to quit.");
    }
}
void Desk::open() {
    engine.activate();
    if (isMinimized()) setWindowState(windowState() & ~Qt::WindowMinimized);
    show();
    raise();
    activateWindow();
    if (dialog) { dialog->show(); dialog->raise(); dialog->activateWindow(); }
}
void Desk::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    brand->setVisible(width()>=1080);
    live->setVisible(width()>=1000);
    rail->setFixedWidth(width()<1050 ? 213 : 276);
    if (!state.isEmpty()) render();
}
QIcon Desk::appIcon(const QString& path) {
    if (path.isEmpty()) return {};
    if (!icons.contains(path)) icons.insert(path,QFileIconProvider().icon(QFileInfo(path)));
    return icons.value(path);
}
void Desk::setPage(bool showMatrix) {
    pages->setCurrentIndex(showMatrix ? 1 : 0);
    highlight(matrix,showMatrix);
    highlight(simple,!showMatrix);
    render();
}

void Desk::send(QString cmd,Object args,QString notice) {
    args["cmd"]=cmd;
    engine.command(args);
    state=engine.state();
    if (!notice.isEmpty() && flag(state,"canUndo")) showToast(notice);
    else toastBar->hide();
    // Defer structural changes until Qt has finished the originating event.
    if (pending) return;
    pending=true;
    QTimer::singleShot(0,this,[this]{pending=false;render();});
}
void Desk::patch(QString id,Object values) {
    if (!id.isEmpty()) send("updateRoute",{{"id",id},{"patch",values}});
}
void Desk::select(QString id) { selected=id; render(); }
void Desk::remove(QString id) {
    if (!id.isEmpty()) send("removeRoute",{{"id",id}},"Route removed");
}
void Desk::clearRoutes() { send("clearAllRoutes",{},"Cleared all routes"); }
void Desk::showToast(QString text) {
    toast->setText(elide(toast,text,width()-115));
    toastBar->show();
    toastTimer.start(5000);
}

void Desk::refresh() {
    auto next=engine.state();
    if (next!=state) { state=next; render(); }
}

void Desk::render() {
    auto routes=state["routes"].toArray();
    auto outputs=state["outputs"].toArray();
    bool muted=flag(state,"panicMute");
    bool clip=false;
    QSet<QString> enabled,ids;
    int count=0;
    for (QJsonValue r : routes) {
        if (r["state"]=="running" || r["state"]=="no_signal") ++count;
        ids.insert(r["id"].toString());
        if (r["enabled"].toBool()) enabled.insert(r["destEndpointId"].toString());
        clip |= r["clipped"].toBool();
    }
    if (tray && (count!=liveCount || trayMute->property("muted").toBool()!=muted)) {
        trayMute->setProperty("muted",muted);
        trayMute->setCheckable(true);
        trayMute->setChecked(muted);
        trayMute->setText(muted ? "Resume Patch Ribbon Outputs" : "Safe Mute Patch Ribbon Outputs");
        tray->setToolTip(muted ? "Patch Ribbon · SAFE MUTE ACTIVE" : QString("Patch Ribbon · %1 live routes").arg(count));
        tray->setIcon(trayGlyph(muted));
    }
    liveCount=count;
    if (!showing) return;
    auto paths=QSet<QString>();
    for (QJsonValue a : state["apps"].toArray()) paths.insert(a["exePath"].toString());
    icons.removeIf([&](auto it){return !paths.contains(it.key());});
    live->setText(QString("●  %1Hz  ·  %2/%3 live").arg(rate(num(state,"engineSampleRate"))).arg(count).arg(routes.size()));
    mute->setText(muted ? "SAFE MUTED" : "SAFE MUTE");
    highlight(mute,muted);
    const auto cableAddon = state["cableAddon"].toObject();
    const bool cableActive = flag(cableAddon,"active");
    cablesBtn->setText(cableActive ? QStringLiteral("\u25cf Cables") : QStringLiteral("\u25cb Cables"));
    cablesBtn->setToolTip(cableActive ? "Patch Cables Add-on \u00b7 Active" : "Patch Cables Add-on \u00b7 Optional");
    cablesBtn->setAccessibleName("Patch Cables Add-on");
    highlight(cablesBtn,cableActive);
    undo->setEnabled(flag(state,"canUndo"));
    undo->setToolTip("Undo "+str(state,"undoLabel"));
    auto bank=state["snapshots"].toArray();
    const auto filled=std::count_if(bank.cbegin(),bank.cend(),[](QJsonValue s){return s["populated"].toBool();});
    const int budget=std::max(20,(width()-945)/std::max(1,int(filled)));
    for (int i=0;i<6;++i) {
        auto slot=bank.at(i).toObject();
        auto b=scenes[i];
        bool used=flag(slot,"populated");
        bool active=num(state,"activeSceneSlot")==i+1;
        auto name=str(slot,"name");
        QString text=QString::number(i+1);
        if (used && width()>=1150) {
            text+=":"+b->fontMetrics().elidedText(name.left(8),Qt::ElideRight,budget).replace("&","&&");
        }
        if (active && flag(state,"sceneModified")) text+="•";
        b->setText(text);
        b->setToolTip(used ? QString("%1 · %2 routes · Shift-click or right-click to edit").arg(name).arg(num(slot,"routeCount"))
            : "Save to empty scene "+text);
        b->setAccessibleName(b->toolTip());
        if (b->property("populated").toBool()!=used) {
            b->setProperty("populated",used);
            b->style()->unpolish(b);
            b->style()->polish(b);
        }
        highlight(b,active);
    }
    if (restore) { QSignalBlocker guard(restore); restore->setChecked(flag(state,"restoreOnLaunch")); }
    auto error=str(state,"saveError");
    warning->setVisible(!error.isEmpty());
    warning->setText(elide(warning,"Save warning · "+error,width()-25));
    if (!ids.contains(selected)) selected=routes.isEmpty() ? QString() : routes.first().toObject()["id"].toString();
    rail->sync();
    quickOptions();
    recipes->setVisible(routes.isEmpty());
    clear->setVisible(!routes.isEmpty());

    for (const auto& id : strips.keys()) if (!ids.contains(id)) {
        auto w=strips.take(id);
        cards->removeWidget(w);
        w->hide();
        w->deleteLater();
    }
    for (auto id : sums.keys()) if (!enabled.contains(id) || lookup(outputs,id).isEmpty()) {
        auto w=sums.take(id)->parentWidget();
        buses->layout()->removeWidget(w);
        w->hide();
        w->deleteLater();
    }
    int pos=0;
    for (QJsonValue o : outputs) {
        clip |= o["busClipped"].toBool();
        auto id=o["id"].toString();
        if (!enabled.contains(id)) continue;
        if (!sums.contains(id)) {
            auto bus=panel("panel");
            auto layout=stack(bus,10,4);
            auto text=label("","strong");
            text->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
            layout->addWidget(text);
            layout->addWidget(sums[id]=new Meter(Meter::Bus,[this]{send("clearClips");}));
        }
        auto meter=sums[id];
        auto bus=meter->parentWidget();
        auto gridLayout=static_cast<QGridLayout*>(buses->layout());
        if (gridLayout->itemAtPosition(pos/2,pos%2)==nullptr ||
            gridLayout->itemAtPosition(pos/2,pos%2)->widget()!=bus)
            gridLayout->addWidget(bus,pos/2,pos%2);
        auto title=bus->findChild<QLabel*>();
        auto busName=QString("BUS · %1    %2ch").arg(o["name"].toString()).arg(o["channels"].toInt());
        title->setText(elide(title,busName,(width()-rail->width()-110)/std::min(2,int(enabled.size()))));
        meter->title(mac ? "POST-LIMITER" : "SUM / PRE-LIMITER",o["busClipped"].toBool());
        ++pos;
    }
    buses->setVisible(pos>0);
    pos=3;
    for (QJsonValue v : routes) {
        auto id=v["id"].toString();
        if (!strips.contains(id)) strips[id]=new RouteCard(*this,id);
        auto w=strips[id];
        if (cards->indexOf(w)!=pos) cards->insertWidget(pos,w);
        w->sync(v.toObject());
        ++pos;
    }
    if (pages->currentIndex()==1) grid->sync();
    if (cableDialog && syncCableDialog) syncCableDialog();
    auto r=lookup(routes,selected);
    QString service=mac ? "Core Audio" : flag(state,"mmcssActive") ? "MMCSS" : "Standby";
    QString info="Signal Trace · Select or create a route to inspect source, engine and output health.";
    health->setText(service+" · "+QString::number(routes.size())+" routes");
    QString delayParts;
    if (r.contains("latencyQueueMs")) {
        const auto ms=[&](const char* key) { return QString::number(qRound(r[key].toDouble())); };
        const bool device=str(r,"sourceKind")=="capture";
        delayParts=QString("Delay ~%1 ms = capture %2 + route buffer %3 + output %4.\n%5")
            .arg(ms("latencyMs"),ms("latencyCaptureMs"),ms("latencyQueueMs"),ms("latencyOutputMs"),
                device ? "Measured from when the input device took the sound to when Windows counts it as played."
                       : "Measured from when the sound plays on the app's own output to when Windows counts it as played here.\n"
                         "Windows does not say when it captured an app, so allow about 5 ms either way.");
    }
    else if (!r.isEmpty()) {
        delayParts=mac ? "On macOS this figure is the audio waiting in Patch Ribbon's own buffer.\n"
                         "The time Core Audio takes to capture and to play it is not counted yet." : "";
    }
    health->setToolTip(delayParts);
    if (!r.isEmpty()) {
        auto pid=num(r,"sourcePid");
        info=QString("∿   %1%2   ›   %3 · Q %4f · %5 ppm   ›   %6 (Ch %7)").arg(str(r,"sourceName"),
            pid ? " (#"+QString::number(pid)+")" : QString(),rate(num(r,"sampleRate")),
            QString::number(num(r,"measuredFillFrames")),QString::number(qRound(r["driftPpm"].toDouble())),
            str(r,"destName"),pairName(num(r,"destChL"),num(r,"destChR")));
        health->setText(QString("~%1 ms est   Buf %2f   XRuns %3/%4/%5   %6").arg(r["latencyMs"].toDouble(),0,'f',1)
            .arg(num(r,"bufferFrames")).arg(num(r,"underruns")).arg(num(r,"overruns")).arg(num(r,"hardResets")).arg(service));
    }
    clips->setVisible(clip);
    trace->setText(elide(trace,info,width()-health->sizeHint().width()-(clip ? 150 : 44)));
    QStringList path;
    for (auto key : {"sourceState","destState","reason"})
        if (!str(r,key).isEmpty()) path << str(r,key);
    trace->setToolTip(path.isEmpty() ? info : info+"\n"+path.join("  \u00b7  "));
    const int interval=routes.isEmpty() ? 200 : mac ? 33 : 16;
    if (!engine.hasMeters()) animation.stop();
    else if (!animation.isActive() || animation.interval()!=interval) animation.start(interval);
}

void Desk::paintLevels() {
    if (!showing) return;
    auto frame=engine.meters();
    rail->peaks(frame["apps"].toObject());
    if (pages->currentIndex()) return;
    auto levels=frame["routes"].toObject();
    auto dests=frame["dests"].toObject();
    for (auto it=strips.begin();it!=strips.end();++it) it.value()->levels(levels[it.key()].toArray());
    for (auto it=sums.begin();it!=sums.end();++it) it.value()->updateFrame(dests[it.key()].toArray());
}
} // namespace ribbon
