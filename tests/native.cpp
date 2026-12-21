#include "Desk.hpp"
#include <stdexcept>

using namespace ribbon;

static void check(bool ok,const char* what) {
    if (!ok) throw std::runtime_error(what);
}
static void drain(int ms=30) {
    QEventLoop loop;
    QTimer::singleShot(ms,&loop,&QEventLoop::quit);
    loop.exec();
}
struct Fixture final : Engine {
    Object s;
    QList<Object> log;
    int frames=0;
    bool visible=false;
    Fixture() {
        Array scenes;
        for (int i=1;i<=6;++i) scenes.append(Object{{"slot",i},{"populated",i<=2},{"name",i==1?"Stream":"Podcast"}});
        s={{"engineSampleRate",48000},{"globalHotkeyActive",true},{"restoreOnLaunch",true},
           {"snapshots",scenes},{"activeSceneSlot",1},{"canUndo",true},{"mmcssActive",true},
           {"outputs",Array{
            Object{{"id","a"},{"name","Studio Headphones"},{"channels",5},{"sampleRate",48000},{"isDefault",true}},
            Object{{"id","b"},{"name","Broadcast Mix"},{"channels",2},{"sampleRate",48000},{"isVirtual",true}},
            Object{{"id","c"},{"name","Monitor Pair"},{"channels",2},{"sampleRate",48000}}}},
           {"apps",Array{Object{{"pid",101},{"exePath",QCoreApplication::applicationFilePath()},{"identityKey","music"},{"name","Music Player"},{"active",true},
                {"endpoint","Studio Headphones"},{"endpointId","a"},{"streamCount",2}},
                Object{{"pid",102},{"identityKey","call"},{"name","Voice Chat"},{"active",false}}}},
           {"inputs",Array{Object{{"id","mic"},{"name","Line / Mic Interface"},{"channels",4},{"sampleRate",48000},{"isDefault",true}}}},
           {"cableAddon",Object{
               {"platform","macos"},
               {"installed",false},
               {"active",false},
               {"bundledAvailable",true},
               {"signingStatus","signed_notarized"},
               {"version","0.5.0"},
               {"cableCount",1},
               {"maxCables",4},
               {"channelsPerCable",2},
               {"patchRibbonCables",Array{}},
               {"thirdPartyCables",Array{Object{
                   {"name","VB-Audio Virtual Cable"},
                   {"playbackId","b"},
                   {"captureId","vb-in"},
                   {"channels",2},
                   {"sampleRate",48000},
                   {"bitDepth",24},
                   {"healthy",true},
                   {"warning",""}
               }}},
               {"statusText","Optional Patch Ribbon Cable add-on is not installed."},
               {"actionHint","Install to route apps or mics into Discord, OBS, or Zoom."},
               {"busy",false},
               {"lastError",""}
           }},
           {"routes",Array{}}};
    }
    Object state() override { return s; }
    void visibility(bool now) override { visible=now; }
    Object meters() override {
        ++frames;
        Object routes;
        for (QJsonValue r : s["routes"].toArray()) routes[r["id"].toString()]=Array{.82,.41,.46,.25,.30,.18,false,.66,.28};
        return {{"routes",routes},{"apps",Object{{"101",.68}}},{"dests",Object{{"b",Array{.77,.59,.51,.39,false}}}}};
    }
    void command(const Object& msg) override {
        log.append(msg);
        auto cmd=str(msg,"cmd");
        auto routes=s["routes"].toArray();
        if (cmd=="setPanicMute") s["panicMute"]=msg["muted"];
        if (cmd=="setRestoreOnLaunch") s["restoreOnLaunch"]=msg["enabled"];
        if (cmd=="addRoute") {
            Object item=msg;
            item["id"]=QString::number(log.size());
            item["enabled"]=true;
            item["sampleRate"]=48000;
            item["bufferFrames"]=480;
            item["latencyMs"]=85.0;
            item["latencyCaptureMs"]=28.0;
            item["latencyQueueMs"]=24.0;
            item["latencyOutputMs"]=33.0;
            item["measuredFillFrames"]=480;
            item["gainDb"]=-2.5;
            item["state"]="running";
            item["srcChR"]=1;
            item["inputMode"]="stereo";
            routes.append(item);
        }
        if (cmd=="updateRoute") {
            for (int i=0;i<routes.size();++i) {
                auto item=routes.at(i).toObject();
                if (item["id"]!=msg["id"]) continue;
                auto patch=msg["patch"].toObject();
                for (auto it=patch.begin();it!=patch.end();++it) item[it.key()]=it.value();
                routes.replace(i,item);
            }
        }
        if (cmd=="removeRoute") {
            for (int i=0;i<routes.size();++i)
                if (routes.at(i)["id"]==msg["id"]) routes.removeAt(i);
        }
        if (cmd=="clearAllRoutes") routes=Array{};
        if (cmd=="installCableAddon") {
            auto addon=s["cableAddon"].toObject();
            int count=std::max(1,num(msg,"cableCount"));
            int ch=num(msg,"channelsPerCable")==8 ? 8 : 2;
            addon["installed"]=true;
            addon["active"]=true;
            addon["cableCount"]=count;
            addon["channelsPerCable"]=ch;
            addon["statusText"]=QString("%1 Patch Ribbon Cable%2 active.").arg(count).arg(count==1 ? "" : "s");
            addon["actionHint"]="Select Patch Ribbon Cable as your microphone in Discord, OBS, or Zoom.";
            Array pr;
            pr.append(Object{{"id","cable-a"},{"name","Patch Ribbon Cable A"},{"playbackId","pr-a"},
                {"captureId","pr-a-in"},{"channels",ch},{"sampleRate",96000},{"bitDepth",32},{"isFloat",true},{"online",true}});
            addon["patchRibbonCables"]=pr;
            s["cableAddon"]=addon;
            auto outs=s["outputs"].toArray();
            bool hasPr=false;
            for (QJsonValue o : outs) if (o["id"]=="pr-a") hasPr=true;
            if (!hasPr) outs.append(Object{{"id","pr-a"},{"name","Patch Ribbon Cable A"},{"channels",ch},
                {"sampleRate",48000},{"isVirtual",true},{"isPatchRibbonCable",true}});
            s["outputs"]=outs;
        }
        if (cmd=="configureCableAddon") {
            auto addon=s["cableAddon"].toObject();
            addon["cableCount"]=std::max(1,num(msg,"cableCount"));
            addon["channelsPerCable"]=num(msg,"channelsPerCable")==8 ? 8 : 2;
            s["cableAddon"]=addon;
        }
        if (cmd=="uninstallCableAddon") {
            auto addon=s["cableAddon"].toObject();
            addon["installed"]=false;
            addon["active"]=false;
            addon["patchRibbonCables"]=Array{};
            addon["statusText"]="Optional Patch Ribbon Cable add-on is not installed.";
            s["cableAddon"]=addon;
            auto outs=s["outputs"].toArray();
            for (int i=outs.size()-1;i>=0;--i) if (outs.at(i)["isPatchRibbonCable"].toBool()) outs.removeAt(i);
            s["outputs"]=outs;
        }
        s["routes"]=routes;
    }
};

int main(int argc,char** argv) {
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    applyTheme();
    try {
        Fixture engine;
        Desk desk(engine,false);
        desk.show();
        drain();
        auto button=[&](QString key) -> QPushButton* {
            for (auto b : desk.findChildren<QPushButton*>())
                if (b->isVisible() && (b->text()==key || b->accessibleName()==key)) return b;
            throw std::runtime_error("missing control: "+key.toStdString());
        };
        auto click=[&](QString key){button(key)->click();drain();};
        auto capture=[&](QString name){
            if (argc>1) check(desk.grab().save(QDir(argv[1]).filePath(name+".png")),"capture");
        };
        check(engine.log.isEmpty(),"launch changed routing");
        capture("empty");
        // Verify 4 Patch Recipes + header controls fit cleanly with zero overlap at minimum 840x540
        desk.resize(840,540);
        drain();
        {
            auto page=desk.findChild<QStackedWidget*>();
            auto scroll=qobject_cast<QScrollArea*>(page->currentWidget());
            check(scroll && !scroll->horizontalScrollBar()->isVisible(),"empty 840px horizontal overflow");
            QList<QPushButton*> recipeBtns;
            for (auto b : desk.findChildren<QPushButton*>())
                if (b->isVisible() && b->objectName()=="recipe") recipeBtns.append(b);
            check(recipeBtns.size()==4,"expected 4 patch recipe cards");
            for (int i=0;i<recipeBtns.size();++i)
                for (int j=i+1;j<recipeBtns.size();++j)
                    check(!recipeBtns[i]->geometry().intersects(recipeBtns[j]->geometry()),"overlapping recipe cards at 840px");
            auto headerBar=desk.findChild<QFrame*>("bar");
            check(headerBar,"missing header bar");
            QList<QPushButton*> hdrBtns;
            for (auto b : headerBar->findChildren<QPushButton*>())
                if (b->isVisible()) hdrBtns.append(b);
            check(hdrBtns.contains(button("Patch Cables Add-on")),"cables header button missing");
            for (int i=0;i<hdrBtns.size();++i)
                for (int j=i+1;j<hdrBtns.size();++j) {
                    const QRect ri(hdrBtns[i]->mapTo(headerBar,QPoint(0,0)),hdrBtns[i]->size());
                    const QRect rj(hdrBtns[j]->mapTo(headerBar,QPoint(0,0)),hdrBtns[j]->size());
                    check(!ri.intersects(rj),"overlapping header controls at 840px");
                }
            capture("empty-840");
        }
        desk.resize(1280,820);
        drain();
        auto captureWidget=[&](QWidget* w,QString name){
            if (argc>1) check(w->grab().save(QDir(argv[1]).filePath(name+".png")),"capture");
        };
        // Verify "Route to Discord or OBS" opens Cables dialog when no virtual cable exists
        {
            const Array savedOutputs=engine.s["outputs"].toArray();
            Array noVirt;
            for (QJsonValue o : savedOutputs) {
                auto obj=o.toObject();
                obj["isVirtual"]=false;
                noVirt.append(obj);
            }
            engine.s["outputs"]=noVirt;
            desk.send("refreshCableStatus");
            drain();
            auto discordBtn=button("Route to Discord or OBS");
            check(discordBtn->isEnabled(),"Discord/OBS recipe must remain enabled without virtual cable");
            discordBtn->click();
            drain();
            auto cd=desk.findChild<QDialog*>();
            check(cd && cd->windowTitle()=="Patch Ribbon Cable Add-on","Discord/OBS recipe did not open Cables dialog");
            check(engine.log.last()["cmd"]=="refreshCableStatus","opening Cables did not refresh status");
            cd->accept();
            drain();
            engine.s["outputs"]=savedOutputs;
            desk.send("refreshCableStatus");
            drain();
        }
        // Test Patch Cables header button -> install -> live update -> uninstall
        {
            click("Patch Cables Add-on");
            check(engine.log.last()["cmd"]=="refreshCableStatus","header Cables click did not refresh");
            auto cd=desk.findChild<QDialog*>();
            check(cd && cd->windowTitle()=="Patch Ribbon Cable Add-on","header Cables did not open dialog");
            captureWidget(cd,"cables-uninstalled");
            bool sawThirdPartyFmt=false;
            for (auto l : cd->findChildren<QLabel*>())
                if (l->isVisible() && l->text().contains("48.0 kHz") && l->text().contains("24-bit")) sawThirdPartyFmt=true;
            check(sawThirdPartyFmt,"Cables dialog missing third-party sampleRate/bitDepth readout");
            click("Install Patch Ribbon Cable");
            check(engine.log.last()["cmd"]=="installCableAddon","install command missing");
            check(flag(engine.s["cableAddon"].toObject(),"active"),"cable addon did not activate");
            // Open dialog must live-update with Uninstall, active cable name, and bit depth
            bool sawCable=false,sawCableFmt=false;
            for (auto l : cd->findChildren<QLabel*>()) {
                if (!l->isVisible()) continue;
                if (l->text().contains("Patch Ribbon Cable A")) sawCable=true;
                if (l->text().contains("96.0 kHz") && l->text().contains("32-bit float")) sawCableFmt=true;
            }
            check(sawCable,"Cables dialog did not live-update active cable list");
            check(sawCableFmt,"Cables dialog missing active cable sampleRate/bitDepth readout");
            check(button("Patch Cables Add-on")->text().contains(QStringLiteral("\u25cf")),"header Cables pill did not light active");
            // Verify output dropdown shows [PATCH CABLE] badge for Patch Ribbon Cable A
            bool sawPatchBadge=false;
            for (auto p : desk.findChildren<QComboBox*>()) {
                if (p->accessibleName()!="Output") continue;
                for (int i=0;i<p->count();++i)
                    if (p->itemText(i).contains("PATCH CABLE")) sawPatchBadge=true;
            }
            check(sawPatchBadge,"missing PATCH CABLE badge in output picker");
            // Verify Discord/OBS recipe prefers Patch Ribbon Cable A
            check(button("Route to Discord or OBS")->toolTip().contains("Patch Ribbon Cable A"),
                "Discord/OBS recipe did not prefer Patch Ribbon Cable A");
            captureWidget(cd,"cables-installed");
            click("Apply Configuration");
            check(engine.log.last()["cmd"]=="configureCableAddon","configure command missing");
            click("Uninstall Cable Add-on");
            check(engine.log.last()["cmd"]=="uninstallCableAddon","uninstall command missing");
            check(!flag(engine.s["cableAddon"].toObject(),"installed"),"uninstall did not clear installed flag");
            click("Done");
            // Test Windows unsigned source-only info tile rendering
            const Object savedAddon=engine.s["cableAddon"].toObject();
            engine.s["cableAddon"]=Object{
                {"platform","windows"},{"installed",false},{"active",false},
                {"bundledAvailable",false},{"signingStatus","unsigned_source_only"},
                {"statusText","Windows driver source ready; signing required."},
                {"thirdPartyCables",Array{Object{{"name","VB-Audio Virtual Cable"},{"channels",2},{"sampleRate",48000},{"bitDepth",24},{"healthy",true},{"warning",""}}}}
            };
            click("Patch Cables Add-on");
            cd=desk.findChild<QDialog*>();
            bool sawWhql=false;
            for (auto l : cd->findChildren<QLabel*>())
                if (l->isVisible() && l->text().contains("WHQL")) sawWhql=true;
            check(sawWhql,"Windows unsigned info tile missing WHQL explanation");
            click("Refresh Status");
            check(engine.log.last()["cmd"]=="refreshCableStatus","Refresh Status button failed");
            captureWidget(cd,"cables-windows-unsigned");
            click("Done");
            engine.s["cableAddon"]=savedAddon;
            // Test Settings -> Manage Patch Cables…
            click("Settings and Quit");
            click("Manage Patch Cables");
            cd=desk.findChild<QDialog*>();
            check(cd && cd->windowTitle()=="Patch Ribbon Cable Add-on","Settings Manage Patch Cables did not open Cables dialog");
            click("Done");
            engine.log.clear();
        }
        auto search=desk.findChild<QLineEdit*>();
        check(search,"source search");
        search->setFocus();
        search->insert("Music");
        QKeyEvent undoText(QEvent::KeyPress,Qt::Key_Z,Qt::ControlModifier);
        QApplication::sendEvent(search,&undoText);
        check(search->text().isEmpty() && engine.log.isEmpty(),"text undo intercepted");
        search->clearFocus();
        desk.setFocus();
#ifdef Q_OS_MACOS
        QKeyEvent editScene(QEvent::KeyPress,Qt::Key_Exclam,Qt::MetaModifier|Qt::ShiftModifier,0,18,0);
        QKeyEvent optionM(QEvent::KeyPress,Qt::Key_micro,Qt::AltModifier,0,46,0);
        QKeyEvent recall(QEvent::KeyPress,Qt::Key_exclamdown,Qt::AltModifier,0,18,0);
#else
        QKeyEvent editScene(QEvent::KeyPress,Qt::Key_Exclam,Qt::ControlModifier|Qt::ShiftModifier,0,0x31,0);
        QKeyEvent optionM(QEvent::KeyPress,Qt::Key_M,Qt::AltModifier);
        QKeyEvent recall(QEvent::KeyPress,Qt::Key_1,Qt::AltModifier);
#endif
        QApplication::sendEvent(&desk,&editScene);
        drain();
        auto editor=desk.findChild<QDialog*>();
        check(editor && editor->isVisible(),"shifted scene shortcut");
        editor->reject();
        drain();
        desk.setFocus();
        QApplication::sendEvent(&desk,&optionM);
        check(engine.s["panicMute"].toBool(),"local mute shortcut");
        engine.toggleMute();
        QApplication::sendEvent(&desk,&recall);
        check(engine.log.last()["cmd"]=="recallSnapshot","recall shortcut");
        drain();
        click("Create route");
        check(engine.log.last()["sourcePid"]==101,"wrong source");
#ifdef Q_OS_MACOS
        check(engine.log.last()["destEndpointId"]=="b","Mac alternate output");
#else
        check(engine.log.last()["destEndpointId"]=="a","Windows default output");
#endif
        auto all=sources(desk.state,false);
        desk.add(all.last(),lookup(desk.state["outputs"].toArray(),"b"));
        drain(150);
        check(engine.frames>0,"meters inactive");
        capture("simple");
        {
            QLabel* delay=nullptr;
            for (auto l : desk.findChildren<QLabel*>())
                if (l->text().contains("ms est")) delay=l;
            check(delay && delay->text().startsWith("~85.0 ms est"),"selected route's delay missing from the health line");
            const auto parts=delay->toolTip();
            check(parts.contains("capture 28") && parts.contains("route buffer 24") && parts.contains("output 33"),
                "delay tooltip does not list its three parts");
        }
        for (auto picker : desk.findChildren<QComboBox*>()) {
            if (!picker->isVisible()) continue;
            for (auto peer : picker->parentWidget()->findChildren<QWidget*>(QString(),Qt::FindDirectChildrenOnly))
                if (peer!=picker && peer->isVisible() && (qobject_cast<QAbstractButton*>(peer) || qobject_cast<QComboBox*>(peer)))
                    check(!picker->geometry().intersects(peer->geometry()),"overlapping route controls");
        }
        auto choose=[&](QString title,QString key) {
            for (auto p : desk.findChildren<QComboBox*>()) {
                if (!p->isVisible() || p->accessibleName()!=title) continue;
                int i=p->findData(key);
                check(i>=0,"missing channel option");
                p->setCurrentIndex(i);
                p->activated(i);
                drain();
                return engine.log.last()["patch"].toObject();
            }
            throw std::runtime_error("missing picker: "+title.toStdString());
        };
        auto slider=desk.findChild<QSlider*>();
        for (auto s : desk.findChildren<QSlider*>()) if (s->isVisible()) { slider=s; break; }
        check(slider && slider->isVisible(),"gain slider missing");
        auto count=engine.log.size();
        slider->setSliderDown(true);
        for (int n=100;n<=300;++n) slider->setValue(n);
        check(engine.log.size()==count,"gain drag rebuilt state per pixel");
        slider->setSliderDown(false);
        drain();
        check(engine.log.size()==count+1 && engine.log.last()["patch"].toObject()["gainDb"]==0,"gain release lost");
        auto patch=choose("Source channel pair","2/3");
        check(patch["srcChL"]==2 && patch["srcChR"]==3,"input pair");
        check(choose("Capture input mode","mono_r")["inputMode"]=="mono_r","mono input");
        check(choose("Route destination","c")["destEndpointId"]=="c","reroute");
        auto routes=engine.s["routes"].toArray();
        auto captureRoute=routes.last().toObject();
        desk.patch(str(captureRoute,"id"),{{"destEndpointId","a"},{"destName","Studio Headphones"}});
        desk.resize(840,540);
        drain();
        auto page=desk.findChild<QStackedWidget*>();
        auto scroll=qobject_cast<QScrollArea*>(page->currentWidget());
        check(scroll && !scroll->horizontalScrollBar()->isVisible(),"narrow multichannel overflow");
        scroll->verticalScrollBar()->setValue(scroll->verticalScrollBar()->maximum());
        drain();
        capture("small-simple");
        desk.resize(1280,820);
        drain();
        click("Reset gain to unity");
        check(engine.log.last()["patch"].toObject()["gainDb"]==0,"gain reset");
        click("Solo on this output only");
        check(engine.log.last()["patch"].toObject()["solo"].toBool(),"solo");
        click("Swap left and right");
        check(engine.log.last()["patch"].toObject()["swapLR"].toBool(),"channel swap");
        click("Sum stereo to mono");
        check(engine.log.last()["patch"].toObject()["mono"].toBool(),"mono");
        auto toggle=button("Mute");
        toggle->click();
        drain();
        check(engine.log.last()["patch"].toObject()["muted"].toBool(),"mute command");
        click("Pause or resume route");
        check(!engine.log.last()["patch"].toObject()["enabled"].toBool(true),"pause command");
        click("Pause or resume route");
        click("SAFE MUTE");
        check(engine.s["panicMute"].toBool(),"Safe Mute");
        click("SAFE MUTED");
        engine.toggleMute();
        drain();
        check(engine.s["panicMute"].toBool(),"global mute callback");
        engine.toggleMute();
        drain();
        click("Matrix view");
        auto table=desk.findChild<QTableView*>();
        check(table && table->model()->columnCount()==3,"matrix outputs");
        capture("matrix");
        click("Expand Multichannel");
        check(table->model()->columnCount()==5,"odd pair expansion");
        auto cell=table->model()->index(0,2);
        table->clicked(cell);
        drain();
        check(engine.log.last()["destChL"]==4 && engine.log.last()["destChR"]==4,"last mono channel");
        table->clicked(table->model()->index(0,2));
        drain();
        table->clicked(table->model()->index(0,2));
        drain();
        check(engine.log.last()["cmd"]=="removeRoute","inspect then unpatch");
        desk.resize(840,540);
        drain();
        capture("small");
        click("Save current routes to a scene slot");
        auto field=desk.findChild<QDialog*>()->findChild<QLineEdit*>();
        field->setText("Studio β");
        desk.hide();
        drain();
        int frames=engine.frames;
        drain(220);
        check(!engine.visible && frames==engine.frames && !field->isVisible(),"hidden updates or orphan dialog");
        desk.open();
        drain();
        check(field->text()=="Studio β" && engine.visible,"scene draft lost");
        click("Save scene");
        check(engine.log.last()["name"]=="Studio β" && engine.log.last()["slot"]==1,"scene command");
        for (auto b : desk.findChildren<QPushButton*>())
            check(!b->isVisible() || b->accessibleName()!="Undo last operation","scene save offered unrelated undo");
        click("Settings and Quit");
        auto box=desk.findChild<QCheckBox*>();
        check(box,"missing restore setting");
        box->click();
        drain();
        check(!engine.s["restoreOnLaunch"].toBool(),"setting");
        click("Done");
        click("Clear Matrix");
        check(engine.s["routes"].toArray().isEmpty(),"clear command");
        click("Undo");
        check(engine.log.last()["cmd"]=="undo","undo dispatch");
        click("Settings and Quit");
        auto quit=button("Quit Patch Ribbon");
        QTimer::singleShot(0,quit,&QPushButton::click);
        QTimer::singleShot(2000,&app,[]{QCoreApplication::exit(2);});
        check(app.exec()==0,"explicit quit failed");
        puts("PASS native controls, mapping, fader batching, narrow layout, shortcuts, meters, restore, scenes, settings, undo and quit");
    } catch (const std::exception& e) {
        fprintf(stderr,"FAIL %s\n",e.what());
        return 1;
    }
}
