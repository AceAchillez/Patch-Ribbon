#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>
#import <WebKit/WebKit.h>

#import "AudioGraph.h"
#import "RouteState.h"
#import "WorkspaceLock.h"
#include <cmath>

static NSString *const appScheme = @"patchribbon";
static NSString *const appHost = @"bundle";

static BOOL isBundleURL(NSURL *url) {
    return [url.scheme isEqual:appScheme] && [url.host isEqual:appHost] &&
        !url.user && !url.password && !url.port && !url.query;
}

static BOOL validFields(NSDictionary *payload, NSArray *strings, NSArray *numbers, NSArray *objects) {
    for (id key in payload) {
        id value = payload[key];
        if ([strings containsObject:key]) {
            if (![value isKindOfClass:NSString.class] || [value length] > 1024) return NO;
        } else if ([numbers containsObject:key]) {
            if (![value isKindOfClass:NSNumber.class] || !std::isfinite([value doubleValue])) return NO;
        } else if ([objects containsObject:key]) {
            if (![value isKindOfClass:NSDictionary.class]) return NO;
        } else {
            return NO;
        }
    }
    return YES;
}

static BOOL validMessage(NSDictionary *message) {
    NSString *cmd = message[@"cmd"];
    if (![cmd isKindOfClass:NSString.class] || cmd.length > 32) return NO;
    if ([@[@"ready", @"quitApp", @"clearAllRoutes", @"undo", @"clearClips"] containsObject:cmd]) return message.count == 1;
    if ([cmd isEqual:@"addRoute"]) {
        return validFields(message, @[@"cmd", @"sourceKind", @"sourceExe", @"sourceIdentityKey", @"sourceName",
            @"sourceEndpointId", @"destEndpointId", @"destName", @"inputMode"],
            @[@"sourcePid", @"srcChL", @"srcChR", @"destChL", @"destChR"], @[]) &&
            [@[@"app", @"capture", @"system"] containsObject:message[@"sourceKind"] ?: @""] &&
            [message[@"destEndpointId"] length] > 0;
    }
    if ([cmd isEqual:@"updateRoute"]) {
        return validFields(message, @[@"cmd", @"id"], @[], @[@"patch"]) && [message[@"id"] length] > 0 &&
            [message[@"patch"] isKindOfClass:NSDictionary.class] &&
            validFields(message[@"patch"], @[@"destEndpointId", @"destName", @"inputMode"],
                @[@"gainDb", @"muted", @"solo", @"swapLR", @"mono", @"enabled", @"srcChL", @"srcChR",
                  @"destChL", @"destChR"], @[]);
    }
    if ([cmd isEqual:@"removeRoute"]) return validFields(message, @[@"cmd", @"id"], @[], @[]) && [message[@"id"] length] > 0;
    if ([cmd isEqual:@"setPanicMute"]) return validFields(message, @[@"cmd"], @[@"muted"], @[]) && message.count == 2;
    if ([cmd isEqual:@"setRestoreOnLaunch"]) return validFields(message, @[@"cmd"], @[@"enabled"], @[]) && message.count == 2;
    if ([@[@"saveSnapshot", @"recallSnapshot", @"clearSnapshot"] containsObject:cmd]) {
        return validFields(message, @[@"cmd", @"name"], @[@"slot"], @[]) && [message[@"slot"] intValue] >= 1 &&
            [message[@"slot"] intValue] <= 6;
    }
    return NO;
}

@interface PRContent : NSObject <WKURLSchemeHandler>
@end

@implementation PRContent {
    NSDictionary<NSString *, NSURL *> *_files;
}
- (instancetype)init {
    if ((self = [super init])) {
        NSURL *root = [NSBundle.mainBundle.resourceURL URLByAppendingPathComponent:@"ui" isDirectory:YES];
        NSDirectoryEnumerator *files = [NSFileManager.defaultManager enumeratorAtURL:root
            includingPropertiesForKeys:@[NSURLIsRegularFileKey] options:NSDirectoryEnumerationSkipsHiddenFiles
            errorHandler:nil];
        NSMutableDictionary *allowed = [NSMutableDictionary dictionary];
        for (NSURL *file in files) {
            NSNumber *regular = nil, *symlink = nil;
            [file getResourceValue:&regular forKey:NSURLIsRegularFileKey error:nil];
            [file getResourceValue:&symlink forKey:NSURLIsSymbolicLinkKey error:nil];
            if (regular.boolValue && !symlink.boolValue) {
                NSString *path = [file.path substringFromIndex:root.path.length];
                allowed[path] = file;
            }
        }
        _files = [allowed copy];
    }
    return self;
}
- (void)webView:(WKWebView *)view startURLSchemeTask:(id<WKURLSchemeTask>)task {
    (void)view;
    NSURL *url = task.request.URL;
    NSURL *file = isBundleURL(url) && [task.request.HTTPMethod isEqual:@"GET"] ? _files[url.path] : nil;
    NSData *data = file ? [NSData dataWithContentsOfURL:file] : nil;
    if (!data) {
        [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorFileDoesNotExist userInfo:nil]];
        return;
    }
    NSDictionary *types = @{
        @"html": @"text/html; charset=utf-8", @"js": @"text/javascript; charset=utf-8",
        @"css": @"text/css; charset=utf-8", @"svg": @"image/svg+xml",
        @"png": @"image/png", @"webp": @"image/webp", @"jpg": @"image/jpeg",
    };
    NSDictionary *headers = @{
        @"Content-Type": types[file.pathExtension] ?: @"application/octet-stream",
        @"X-Content-Type-Options": @"nosniff",
        @"Content-Security-Policy": @"default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'none'; frame-ancestors 'none'; frame-src 'none'; object-src 'none'; base-uri 'none'; form-action 'none'",
    };
    NSHTTPURLResponse *response = [[NSHTTPURLResponse alloc] initWithURL:url statusCode:200
                                                           HTTPVersion:@"HTTP/1.1" headerFields:headers];
    [task didReceiveResponse:response];
    [task didReceiveData:data];
    [task didFinish];
}
- (void)webView:(WKWebView *)view stopURLSchemeTask:(id<WKURLSchemeTask>)task { (void)view; (void)task; }
@end

@interface PRWebView : WKWebView
@end
@implementation PRWebView
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender { (void)sender; return NSDragOperationNone; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender { (void)sender; return NO; }
@end

@interface PRApp : NSObject <NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate, WKScriptMessageHandler>
- (void)toggleSafeMute:(id)sender;
@end

static OSStatus pressedHotkey(EventHandlerCallRef next, EventRef event, void *context) {
    (void)next;
    EventHotKeyID key{};
    if (GetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, nullptr,
                          sizeof(key), nullptr, &key) != noErr ||
        key.signature != 'PRbn' || key.id != 1) return eventNotHandledErr;
    PRApp *app = (__bridge PRApp *)context;
    [app toggleSafeMute:nil];
    return noErr;
}

@implementation PRApp {
    NSWindow *_window;
    WKWebView *_view;
    PRRouteState *_state;
    NSStatusItem *_status;
    NSMenuItem *_muteItem;
    NSTimer *_uiTimer, *_inventoryTimer;
    EventHandlerRef _hotkeyHandler;
    EventHotKeyRef _hotkey;
    BOOL _ready;
    int _workspaceLock;
    NSDictionary *_lastSnapshot;
    NSMutableSet<NSString *> *_sentIcons;
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    NSURL *workspace = patchRibbonWorkspace();
    _workspaceLock = lockWorkspace(workspace);
    if (_workspaceLock < 0) {
        if (errno == EWOULDBLOCK) {
            for (NSRunningApplication *app in
                [NSRunningApplication runningApplicationsWithBundleIdentifier:NSBundle.mainBundle.bundleIdentifier]) {
                if (app.processIdentifier != getpid()) [app activateWithOptions:0];
            }
        } else {
            NSAlert *alert = [NSAlert new];
            alert.messageText = @"Patch Ribbon could not open its workspace";
            alert.informativeText = @"Check that your Application Support folder is writable.";
            [alert runModal];
        }
        [NSApp terminate:nil];
        return;
    }
    NSURL *url = [workspace URLByAppendingPathComponent:@"state.json"];
    _state = [[PRRouteState alloc] initWithStateURL:url asynchronousGraph:YES];
    _sentIcons = [NSMutableSet set];

    NSMenu *menuBar = [NSMenu new];
    NSMenuItem *appItem = [NSMenuItem new];
    appItem.submenu = [[NSMenu alloc] initWithTitle:@"Patch Ribbon"];
    [appItem.submenu addItemWithTitle:@"About Patch Ribbon" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [appItem.submenu addItem:NSMenuItem.separatorItem];
    [appItem.submenu addItemWithTitle:@"Quit Patch Ribbon" action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem.submenu insertItemWithTitle:@"Hide Patch Ribbon" action:@selector(hide:) keyEquivalent:@"h" atIndex:1];
    [menuBar addItem:appItem];
    NSMenuItem *edit = [NSMenuItem new];
    edit.submenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [edit.submenu addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    [edit.submenu addItem:NSMenuItem.separatorItem];
    [edit.submenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [edit.submenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [edit.submenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [edit.submenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    [menuBar addItem:edit];
    NSMenuItem *window = [NSMenuItem new];
    window.submenu = [[NSMenu alloc] initWithTitle:@"Window"];
    [window.submenu addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    [window.submenu addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [menuBar addItem:window];
    NSApp.windowsMenu = window.submenu;
    NSApp.mainMenu = menuBar;

    _status = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    _status.menu = [NSMenu new];
    NSMenuItem *open = [_status.menu addItemWithTitle:@"Open Patch Ribbon" action:@selector(showWindow:) keyEquivalent:@""];
    open.target = self;
    _muteItem = [_status.menu addItemWithTitle:@"Safe Mute" action:@selector(toggleSafeMute:) keyEquivalent:@""];
    _muteItem.target = self;
    [_status.menu addItem:NSMenuItem.separatorItem];
    [_status.menu addItemWithTitle:@"Quit Patch Ribbon" action:@selector(terminate:) keyEquivalent:@""];
    [self refreshStatus];

    EventTypeSpec type{kEventClassKeyboard, kEventHotKeyPressed};
    if (InstallApplicationEventHandler(pressedHotkey, 1, &type, (__bridge void *)self, &_hotkeyHandler) == noErr) {
        EventHotKeyID key{'PRbn', 1};
        _state.hotkeyActive = RegisterEventHotKey(kVK_ANSI_M, controlKey | optionKey | shiftKey, key,
                                                 GetApplicationEventTarget(), 0, &_hotkey) == noErr;
    }

    WKWebViewConfiguration *config = [WKWebViewConfiguration new];
    config.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    config.preferences.javaScriptCanOpenWindowsAutomatically = NO;
    [config setURLSchemeHandler:[PRContent new] forURLScheme:appScheme];
    [config.userContentController addScriptMessageHandler:self name:@"patchRibbon"];
    _view = [[PRWebView alloc] initWithFrame:NSZeroRect configuration:config];
    _view.navigationDelegate = self;
    _view.allowsBackForwardNavigationGestures = NO;
    _view.allowsLinkPreview = NO;

    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1280, 820)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Patch Ribbon";
    _window.minSize = NSMakeSize(840, 570);
    _window.backgroundColor = [NSColor colorWithSRGBRed:23/255.0 green:22/255.0 blue:21/255.0 alpha:1];
    _window.delegate = self;
    _window.contentView = _view;
    [_window center];
    [_view loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"patchribbon://bundle/index.html"]]];
    [self showWindow:nil];

    _uiTimer = [NSTimer scheduledTimerWithTimeInterval:1.0/30.0 target:self
        selector:@selector(sendMeters) userInfo:nil repeats:YES];
    _inventoryTimer = [NSTimer scheduledTimerWithTimeInterval:1.0 target:self
        selector:@selector(refreshInventory) userInfo:nil repeats:YES];
}

- (void)showWindow:(id)sender {
    (void)sender;
    [NSApp activateIgnoringOtherApps:YES];
    [_window makeKeyAndOrderFront:nil];
}
- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender hasVisibleWindows:(BOOL)visible {
    (void)sender;
    if (!visible) [self showWindow:nil];
    return YES;
}
- (BOOL)windowShouldClose:(NSWindow *)sender { [sender orderOut:nil]; return NO; }

- (void)refreshStatus {
    BOOL muted = _state.isSafeMuted;
    NSString *symbol = muted ? @"speaker.slash.fill" : @"point.3.connected.trianglepath.dotted";
    _status.button.image = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:@"Patch Ribbon"];
    _status.button.toolTip = muted ? @"Patch Ribbon · Safe Muted" : @"Patch Ribbon · Routing enabled";
    _muteItem.title = muted ? @"Resume Patch Ribbon Outputs" : @"Safe Mute Patch Ribbon Outputs";
}
- (void)toggleSafeMute:(id)sender {
    (void)sender;
    [_state handleCommand:@{@"cmd": @"setPanicMute", @"muted": @(!_state.isSafeMuted)}];
    [self refreshStatus];
    [self sendState:YES];
}

- (void)post:(NSString *)type data:(NSDictionary *)data {
    if (!_ready) return;
    [_view callAsyncJavaScript:@"window.patchRibbonReceive?.(message);"
                     arguments:@{@"message": @{@"type": type, @"data": data}}
                       inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
}
- (void)sendState:(BOOL)force {
    if (!_ready) return;
    NSDictionary *snapshot = [_state snapshot];
    if (force || ![snapshot isEqual:_lastSnapshot]) {
        _lastSnapshot = snapshot;
        [self post:@"state" data:snapshot];
    }
    NSMutableDictionary *icons = [NSMutableDictionary dictionary];
    for (NSDictionary *app in snapshot[@"apps"]) {
        NSString *path = app[@"exePath"];
        if (!path.length || [_sentIcons containsObject:path]) continue;
        NSImage *icon = [NSWorkspace.sharedWorkspace iconForFile:path];
        NSRect rect = NSMakeRect(0, 0, 32, 32);
        CGImageRef cg = [icon CGImageForProposedRect:&rect context:nil hints:nil];
        if (!cg) continue;
        NSData *png = [[[NSBitmapImageRep alloc] initWithCGImage:cg] representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
        if (!png) continue;
        icons[path] = [@"data:image/png;base64," stringByAppendingString:[png base64EncodedStringWithOptions:0]];
        [_sentIcons addObject:path];
    }
    if (icons.count) [self post:@"icons" data:icons];
}
- (void)sendMeters {
    if (_ready && _window.isVisible) [self post:@"meters" data:_state.graph.meters];
}
- (void)refreshInventory {
    [_state refreshInventory];
    [self sendState:NO];
}
- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)message {
    (void)controller;
    if (![message.name isEqual:@"patchRibbon"] || !message.frameInfo.isMainFrame ||
        !isBundleURL(message.frameInfo.request.URL) ||
        ![message.frameInfo.request.URL.path isEqual:@"/index.html"] ||
        ![message.body isKindOfClass:NSDictionary.class]) return;
    NSDictionary *body = message.body;
    if (!validMessage(body)) return;
    NSString *command = body[@"cmd"];
    if ([command isEqual:@"ready"]) {
        _ready = YES;
        [_sentIcons removeAllObjects];
        [self sendState:YES];
    } else if (_ready && [command isEqual:@"quitApp"]) {
        [NSApp terminate:nil];
    } else if (_ready && [_state handleCommand:body]) {
        [self refreshStatus];
        [self sendState:YES];
    }
}
- (void)webView:(WKWebView *)view decidePolicyForNavigationAction:(WKNavigationAction *)action
    decisionHandler:(void (^)(WKNavigationActionPolicy))decision {
    (void)view;
    NSURL *url = action.request.URL;
    BOOL allowed = action.targetFrame.isMainFrame && isBundleURL(url) && [url.path isEqual:@"/index.html"] &&
        action.navigationType == WKNavigationTypeOther;
    decision(allowed ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView *)view {
    _ready = NO;
    [view loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"patchribbon://bundle/index.html"]]];
}
- (void)applicationWillTerminate:(NSNotification *)note {
    (void)note;
    [_state handleCommand:@{@"cmd": @"setPanicMute", @"muted": @YES}];
    [_state flush];
    [_uiTimer invalidate];
    [_inventoryTimer invalidate];
    // Ownership is released by the OS after process-wide audio teardown.
    [_view.configuration.userContentController removeScriptMessageHandlerForName:@"patchRibbon"];
    if (_hotkey) UnregisterEventHotKey(_hotkey);
    if (_hotkeyHandler) RemoveEventHandler(_hotkeyHandler);
}
@end

int main() {
    @autoreleasepool {
        NSApplication *application = NSApplication.sharedApplication;
        [application setActivationPolicy:NSApplicationActivationPolicyRegular];
        PRApp *delegate = [PRApp new];
        application.delegate = delegate;
        [application run];
    }
    return 0;
}
