#include "Desk.hpp"

namespace ribbon {
// Handle physical shortcuts only in the desk. Let native editors process their
// own undo and text input, including Option-composed characters on macOS.
bool Desk::eventFilter(QObject* target,QEvent* event) {
    if (event->type()!=QEvent::KeyPress) return false;
    auto widget=qobject_cast<QWidget*>(target);
    if (!widget || widget->window()!=this || QApplication::activeModalWidget()) return false;
    auto focus=QApplication::focusWidget();
    if (qobject_cast<QLineEdit*>(focus) || qobject_cast<QComboBox*>(focus) ||
        qobject_cast<QLineEdit*>(widget) || qobject_cast<QComboBox*>(widget)) return false;
    auto e=static_cast<QKeyEvent*>(event);
    auto mods=e->modifiers();
    int key=e->key();
#ifdef Q_OS_MACOS
    constexpr auto ctrl=Qt::MetaModifier;
    // ANSI physical key codes are not consecutive for 5 and 6.
    constexpr unsigned digits[]={18,19,20,21,23,22};
    for (int i=0;i<6;++i) if (e->nativeVirtualKey()==digits[i]) key=Qt::Key_1+i;
    if (e->nativeVirtualKey()==46) key=Qt::Key_M;
#else
    constexpr auto ctrl=Qt::ControlModifier;
    if (e->nativeVirtualKey()>=0x31 && e->nativeVirtualKey()<=0x36) key=int(e->nativeVirtualKey());
#endif
    const int slot=key-Qt::Key_0;
    if (e->matches(QKeySequence::Undo)) {
        if (flag(state,"canUndo")) send("undo");
    } else if (mods==ctrl && key==Qt::Key_M) setPage(pages->currentIndex()==0);
    else if (mods==Qt::AltModifier && key==Qt::Key_M) engine.toggleMute();
    else if (slot>=1 && slot<=6 && mods==(ctrl|Qt::ShiftModifier)) scene(slot,true);
    else if (slot>=1 && slot<=6 && mods==Qt::AltModifier) {
        if (state["snapshots"].toArray().at(slot-1)["populated"].toBool()) scene(slot,false);
    } else return false;
    return true;
}

void Desk::showEditor(QDialog* d) {
    if (dialog) dialog->close();
    dialog=d;
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->setWindowModality(Qt::WindowModal);
    d->setMinimumWidth(390);
    d->show();
}
void Desk::scene(int slot,bool edit) {
    const auto sceneData=state["snapshots"].toArray().at(slot-1).toObject();
    auto name=str(sceneData,"name");
    bool populated=flag(sceneData,"populated");
    if (populated && !edit) {
        send("recallSnapshot",{{"slot",slot}},"Recalled "+name);
        return;
    }
    auto d=new QDialog(this);
    d->setWindowTitle("Save scene");
    auto layout=stack(d,18,12);
    layout->addWidget(label(QString("Scene Slot %1").arg(slot),"heading"));
    layout->addWidget(label(QString("Save the current %1 routes to this slot.").arg(state["routes"].toArray().size()),"hint"));
    auto field=new QLineEdit(name);
    field->setPlaceholderText("Scene name");
    field->setAccessibleName("Scene name");
    field->setMaxLength(1024);
    field->selectAll();
    layout->addWidget(field);
    auto actions=row(nullptr);
    if (populated) actions->addWidget(button("Clear Slot","Clear scene",[this,slot,d]{
        send("clearSnapshot",{{"slot",slot}});
        d->accept();
    },"danger"));
    actions->addStretch();
    actions->addWidget(button("Cancel","Cancel",[d]{d->reject();}));
    auto commit=[this,field,d,slot] {
        auto title=field->text().trimmed();
        if (title.isEmpty()) title=QString("Scene %1").arg(slot);
        send("saveSnapshot",{{"slot",slot},{"name",title}});
        d->accept();
    };
    actions->addWidget(button(populated ? "Overwrite" : "Save Scene","Save scene",commit,"primary"));
    connect(field,&QLineEdit::returnPressed,d,commit);
    layout->addLayout(actions);
    showEditor(d);
    field->setFocus();
}

void Desk::settings() {
    auto d=new QDialog(this);
    d->setWindowTitle("Patch Ribbon Settings");
    auto layout=stack(d,20,12);
    layout->addWidget(label("Patch Ribbon Settings","heading"));
    restore=new QCheckBox("Restore last workspace on launch");
    restore->setChecked(flag(state,"restoreOnLaunch"));
    connect(restore,&QCheckBox::clicked,this,[this](bool on){send("setRestoreOnLaunch",{{"enabled",on}});});
    layout->addWidget(restore);
    layout->addWidget(label("Restored workspaces start with Safe Mute engaged.","hint"));
    layout->addWidget(label("Global Safe Mute Hotkey","strong"));
#ifdef Q_OS_MACOS
    QString shortcut="Control+Option+Shift+M";
    QString location="menu bar";
#else
    QString shortcut="Ctrl+Alt+Shift+M";
    QString location="system tray";
#endif
    bool registered=flag(state,"globalHotkeyActive");
    layout->addWidget(label(shortcut+(registered ? " · ACTIVE" : " · UNAVAILABLE"),registered ? "aqua" : "alert"));
    layout->addWidget(label("Closing the window keeps routes running.\nReopen Patch Ribbon from the "+location+".","hint"));
    auto cableTile=panel("tile");
    auto cableRow=row(cableTile,10,10);
    auto cableMeta=stack(nullptr,0,2);
    cableMeta->addWidget(label("Patch Ribbon Cable Add-on","strong"));
    const auto addon=state["cableAddon"].toObject();
    const bool cableActive=flag(addon,"active");
    const bool cableInstalled=flag(addon,"installed");
    const int cableCount=num(addon,"cableCount");
    QString cableStatus=cableActive
        ? (cableCount>0 ? QString("%1 cable%2 \u00b7 ACTIVE").arg(cableCount).arg(cableCount==1 ? "" : "s") : QString("ACTIVE"))
        : cableInstalled ? QString("INSTALLED") : QString("Not installed (optional)");
    cableMeta->addWidget(label(cableStatus,(cableActive || cableInstalled) ? "aqua" : "hint"));
    cableRow->addLayout(cableMeta,1);
    cableRow->addWidget(button("Manage Patch Cables\u2026","Manage Patch Cables",[this,d]{
        d->accept();
        cables();
    }));
    layout->addWidget(cableTile);
    auto actions=row(nullptr);
    actions->addWidget(button("Quit Patch Ribbon","Quit Patch Ribbon",[]{QCoreApplication::exit(0);},"danger"));
    actions->addStretch();
    actions->addWidget(button("Done","Close settings",[d]{d->accept();},"primary"));
    layout->addLayout(actions);
    showEditor(d);
}
} // namespace ribbon
