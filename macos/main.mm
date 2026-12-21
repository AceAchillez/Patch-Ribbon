#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import "AudioGraph.h"
#import "CableManager.h"
#import "RouteState.h"
#import "WorkspaceLock.h"
#include "../native/Desk.hpp"

using namespace ribbon;

// React to Dock clicks even when the process is already frontmost. Qt keeps
// ownership of NSApplication's delegate and the other Apple event handlers.
@interface PRReopenHandler : NSObject
@property(copy) void (^openDesk)(void);
@end
@implementation PRReopenHandler
- (void)reopen:(NSAppleEventDescriptor *)event reply:(NSAppleEventDescriptor *)reply {
    (void)event;
    (void)reply;
    if (self.openDesk) self.openDesk();
}
@end

namespace {
Object convert(NSDictionary *dictionary) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:dictionary options:0 error:nil];
    if (!data) return {};
    return QJsonDocument::fromJson(QByteArray::fromRawData(static_cast<const char *>(data.bytes), data.length)).object();
}

class MacEngine final : public Engine {
    PRRouteState *audio;
    EventHandlerRef handler = nullptr;
    EventHotKeyRef key = nullptr;
    id observer, termination;
    PRReopenHandler *dock;
    QMetaObject::Connection quitting;
    bool stopped = false;
    void shutdown() {
        if (stopped) return;
        stopped = true;
        [audio handleCommand:@{@"cmd":@"setPanicMute",@"muted":@YES}];
        [audio flush];
    }
    static OSStatus hotkey(EventHandlerCallRef, EventRef event, void *context) {
        EventHotKeyID code{};
        if (GetEventParameter(event,kEventParamDirectObject,typeEventHotKeyID,nullptr,
            sizeof(code),nullptr,&code) != noErr || code.signature != 'PRbn' || code.id != 1)
            return eventNotHandledErr;
        auto *engine = static_cast<MacEngine *>(context);
        if (engine->toggleMute) engine->toggleMute();
        return noErr;
    }
public:
    explicit MacEngine(NSURL *workspace) {
        audio = [[PRRouteState alloc] initWithStateURL:[workspace URLByAppendingPathComponent:@"state.json"]
            asynchronousGraph:YES];
        if (!audio.cables) {
            audio.cables = [[PRCableManager alloc] initWithReadOnly:NO];
        }
        EventTypeSpec spec{kEventClassKeyboard,kEventHotKeyPressed};
        if (InstallApplicationEventHandler(hotkey,1,&spec,this,&handler) == noErr)
            audio.hotkeyActive = RegisterEventHotKey(kVK_ANSI_M,controlKey | optionKey | shiftKey,
                EventHotKeyID{'PRbn',1},GetApplicationEventTarget(),0,&key) == noErr;
        dock = [PRReopenHandler new];
        dock.openDesk = ^{ if (reopen && !stopped) reopen(); };
        QTimer::singleShot(0,qApp,[this]{
            [NSAppleEventManager.sharedAppleEventManager setEventHandler:dock andSelector:@selector(reopen:reply:)
                forEventClass:kCoreEventClass andEventID:kAEReopenApplication];
        });
        quitting = QObject::connect(qApp,&QCoreApplication::aboutToQuit,qApp,[this]{shutdown();});
        termination = [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationWillTerminateNotification
            object:NSApp queue:nil usingBlock:^(NSNotification *) { shutdown(); }];
        observer = [NSNotificationCenter.defaultCenter addObserverForName:NSApplicationDidBecomeActiveNotification
            object:NSApp queue:nil usingBlock:^(NSNotification *) {
                if (!stopped && reopen && !NSApp.keyWindow && !NSApp.isHidden) reopen();
            }];
    }
    ~MacEngine() override {
        QObject::disconnect(quitting);
        [NSAppleEventManager.sharedAppleEventManager removeEventHandlerForEventClass:kCoreEventClass
            andEventID:kAEReopenApplication];
        [NSNotificationCenter.defaultCenter removeObserver:termination];
        [NSNotificationCenter.defaultCenter removeObserver:observer];
        if (key) UnregisterEventHotKey(key);
        if (handler) RemoveEventHandler(handler);
        shutdown();
    }
    void activate() override { [NSApp activate]; }
    Object state() override { @autoreleasepool { return convert([audio snapshot]); } }
    Object meters() override { @autoreleasepool { return convert([audio.graph meters]); } }
    bool hasMeters() const override { return audio.graph.hasMeterSources; }
    void tick(bool visible) override {
        @autoreleasepool {
            if (visible || audio.hasRoutes || audio.graph.hasPendingDrains || audio.cables.busy) [audio refreshInventory];
            else [audio flush];
        }
    }
    void command(const Object& message) override {
        const auto bytes = QJsonDocument(message).toJson(QJsonDocument::Compact);
        NSDictionary *cmd = [NSJSONSerialization JSONObjectWithData:
            [NSData dataWithBytes:bytes.constData() length:bytes.size()] options:0 error:nil];
        if (cmd) [audio handleCommand:cmd];
    }
};
}

int main(int argc,char **argv) {
    QApplication app(argc,argv);
    @autoreleasepool {
        app.setApplicationName("Patch Ribbon");
        NSURL *workspace = patchRibbonWorkspace();
        // Hold until the OS tears down the whole audio process.
        if (lockWorkspace(workspace) < 0) {
            if (errno != EWOULDBLOCK) {
                QMessageBox::critical(nullptr,"Patch Ribbon","Cannot open the Application Support workspace.");
                return 1;
            }
            for (NSRunningApplication *other in [NSRunningApplication
                 runningApplicationsWithBundleIdentifier:NSBundle.mainBundle.bundleIdentifier])
                if (other.processIdentifier != getpid()) [other activateWithOptions:0];
            return 0;
        }
        applyTheme();
        MacEngine engine(workspace);
        Desk desk(engine);
        QMenuBar menu;
        auto file=menu.addMenu("File");
        auto quit=file->addAction("Quit Patch Ribbon",[]{ QCoreApplication::exit(0); });
        quit->setMenuRole(QAction::QuitRole);
        quit->setShortcut(QKeySequence::Quit);
        auto edit=menu.addMenu("Edit");
        auto editing=[&](QString title,QKeySequence::StandardKey key,auto fn) {
            auto action=edit->addAction(title,[&,fn,key]{
                if (auto field=qobject_cast<QLineEdit*>(QApplication::focusWidget())) (field->*fn)();
                else if (key==QKeySequence::Undo && flag(desk.state,"canUndo")) desk.send("undo");
            });
            action->setShortcut(key);
        };
        editing("Undo",QKeySequence::Undo,&QLineEdit::undo);
        editing("Cut",QKeySequence::Cut,&QLineEdit::cut);
        editing("Copy",QKeySequence::Copy,&QLineEdit::copy);
        editing("Paste",QKeySequence::Paste,&QLineEdit::paste);
        editing("Select All",QKeySequence::SelectAll,&QLineEdit::selectAll);
        auto window=menu.addMenu("Window");
        window->addAction("Close",[]{
            if (auto active=QApplication::activeWindow()) active->close();
        })->setShortcut(QKeySequence::Close);
        window->addAction("Minimize",&desk,&QWidget::showMinimized)->setShortcut(Qt::CTRL|Qt::Key_M);
        window->addAction("Open Patch Ribbon",&desk,&Desk::open);
        // Drain AppKit window and accessibility objects while their Qt owners are alive.
        @autoreleasepool {
            desk.show();
            return app.exec();
        }
    }
}
