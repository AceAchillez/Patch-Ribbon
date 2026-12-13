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
            item["latencyMs"]=12.4;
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
