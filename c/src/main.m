// Cocoa shell: one window holding a WKWebView, a native menu bar, and the app:// scheme that serves the UI and the JSON API.
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core.h"

static NSData *g_index_html;

static NSData *json_data(char *own) { // takes ownership of a malloc'd string
    NSData *d = [NSData dataWithBytes:own length:strlen(own)];
    free(own);
    return d;
}

static NSData *route(NSString *method, NSString *path, NSData *body, int *status, NSString **mime) {
    *status = 200;
    *mime = @"application/json";
    if ([method isEqualToString:@"GET"]) {
        if ([path isEqualToString:@"/"]) {
            *mime = @"text/html; charset=utf-8";
            return g_index_html;
        }
        if ([path isEqualToString:@"/api/state"]) return json_data(wtm_state());
        if ([path isEqualToString:@"/api/chats"]) return json_data(wtm_chats());
        if ([path isEqualToString:@"/api/config"]) return json_data(wtm_config());
    } else if ([method isEqualToString:@"POST"] && [path hasPrefix:@"/api/"]) {
        const char *name = [[path substringFromIndex:5] UTF8String];
        return json_data(wtm_action(name, body.bytes, body.length, status));
    }
    *status = 404;
    return [@"{\"error\":\"not found\"}" dataUsingEncoding:NSUTF8StringEncoding];
}

@interface AppDelegate : NSObject <NSApplicationDelegate, WKURLSchemeHandler, WKScriptMessageHandler, WKNavigationDelegate>
@property(strong) NSWindow *window;
@property(strong) WKWebView *web;
@property(strong) NSMutableSet<NSValue *> *live; // scheme tasks still waiting for a reply
@property(strong) NSMenuItem *editorItem;
@end

@implementation AppDelegate

- (void)webView:(WKWebView *)webView startURLSchemeTask:(id<WKURLSchemeTask>)task {
    NSValue *key = [NSValue valueWithNonretainedObject:task];
    @synchronized(self.live) { [self.live addObject:key]; }
    NSURLRequest *req = task.request;
    NSData *body = req.HTTPBody;
    if (!body && req.HTTPBodyStream) {
        NSMutableData *acc = [NSMutableData data];
        NSInputStream *in = req.HTTPBodyStream;
        [in open];
        uint8_t buf[8192];
        NSInteger n;
        while ((n = [in read:buf maxLength:sizeof buf]) > 0) [acc appendBytes:buf length:(NSUInteger)n];
        [in close];
        body = acc;
    }
    NSString *method = req.HTTPMethod ?: @"GET";
    NSString *path = req.URL.path.length ? req.URL.path : @"/";
    NSURL *url = req.URL;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        int status;
        NSString *mime;
        NSData *data = route(method, path, body ?: [NSData data], &status, &mime);
        dispatch_async(dispatch_get_main_queue(), ^{
            @synchronized(self.live) {
                if (![self.live containsObject:key]) return; // WebKit cancelled the task
                [self.live removeObject:key];
            }
            NSDictionary *h = @{@"Content-Type" : mime, @"Cache-Control" : @"no-store", @"Content-Length" : [NSString stringWithFormat:@"%lu", (unsigned long)data.length]};
            NSHTTPURLResponse *resp = [[NSHTTPURLResponse alloc] initWithURL:url statusCode:status HTTPVersion:@"HTTP/1.1" headerFields:h];
            [task didReceiveResponse:resp];
            [task didReceiveData:data];
            [task didFinish];
        });
    });
}

- (void)webView:(WKWebView *)webView stopURLSchemeTask:(id<WKURLSchemeTask>)task {
    @synchronized(self.live) { [self.live removeObject:[NSValue valueWithNonretainedObject:task]]; }
}

// The page is the whole app; refuse to navigate anywhere else.
- (void)webView:(WKWebView *)webView decidePolicyForNavigationAction:(WKNavigationAction *)action decisionHandler:(void (^)(WKNavigationActionPolicy))handler {
    handler([action.request.URL.scheme isEqualToString:@"app"] ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}

- (void)userContentController:(WKUserContentController *)ucc didReceiveScriptMessage:(WKScriptMessage *)m {
    NSString *s = [m.body isKindOfClass:[NSString class]] ? m.body : @"";
    if ([s isEqualToString:@"drag"]) {
        NSEvent *e = NSApp.currentEvent;
        if (e) [self.window performWindowDragWithEvent:e];
    } else if ([s isEqualToString:@"zoom"]) {
        [self.window zoom:nil];
    } else if ([s isEqualToString:@"chooseFolder"]) {
        NSOpenPanel *p = [NSOpenPanel openPanel];
        p.canChooseDirectories = YES;
        p.canChooseFiles = NO;
        p.allowsMultipleSelection = YES;
        p.prompt = @"Add";
        p.message = @"Choose folders that contain your git repositories";
        [p beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse r) {
            if (r != NSModalResponseOK) return;
            NSMutableArray *paths = [NSMutableArray array];
            for (NSURL *u in p.URLs) [paths addObject:u.path];
            NSData *j = [NSJSONSerialization dataWithJSONObject:paths options:0 error:nil];
            NSString *js = [NSString stringWithFormat:@"window.wtm && window.wtm.folders(%@)", [[NSString alloc] initWithData:j encoding:NSUTF8StringEncoding]];
            [self.web evaluateJavaScript:js completionHandler:nil];
        }];
    } else if ([s isEqualToString:@"refreshMenu"]) {
        self.editorItem.title = [NSString stringWithFormat:@"Open in %s", wtm_editor()];
    }
}

- (void)menuCommand:(NSMenuItem *)item {
    NSString *js = [NSString stringWithFormat:@"window.wtm && window.wtm.cmd(\"%@\")", item.representedObject];
    [self.web evaluateJavaScript:js completionHandler:nil];
}

static NSMenuItem *add(NSMenu *menu, NSString *title, SEL action, NSString *key, NSEventModifierFlags mods, id target, NSString *cmd) {
    NSMenuItem *it = [[NSMenuItem alloc] initWithTitle:title action:action keyEquivalent:key ?: @""];
    it.keyEquivalentModifierMask = mods;
    it.target = target;
    it.representedObject = cmd;
    [menu addItem:it];
    return it;
}

- (void)buildMenu {
    const NSEventModifierFlags C = NSEventModifierFlagCommand, S = NSEventModifierFlagShift;
    NSString *bs = [NSString stringWithFormat:@"%C", (unichar)NSBackspaceCharacter];
    NSMenu *bar = [[NSMenu alloc] init];
    NSMenuItem *holder;
    NSMenu *m;

    // App menu
    holder = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    m = [[NSMenu alloc] initWithTitle:@"Worktree Manager"];
    add(m, @"About Worktree Manager", @selector(orderFrontStandardAboutPanel:), @"", 0, nil, nil);
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Settings…", @selector(menuCommand:), @",", C, self, @"settings");
    [m addItem:[NSMenuItem separatorItem]];
    NSMenuItem *services = add(m, @"Services", nil, @"", 0, nil, nil);
    NSMenu *svc = [[NSMenu alloc] initWithTitle:@"Services"];
    services.submenu = svc;
    NSApp.servicesMenu = svc;
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Hide Worktree Manager", @selector(hide:), @"h", C, nil, nil);
    add(m, @"Hide Others", @selector(hideOtherApplications:), @"h", C | NSEventModifierFlagOption, nil, nil);
    add(m, @"Show All", @selector(unhideAllApplications:), @"", 0, nil, nil);
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Quit Worktree Manager", @selector(terminate:), @"q", C, nil, nil);
    holder.submenu = m;

    // Worktree
    holder = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    m = [[NSMenu alloc] initWithTitle:@"Worktree"];
    SEL cmd = @selector(menuCommand:);
    self.editorItem = add(m, [NSString stringWithFormat:@"Open in %s", wtm_editor()], cmd, @"o", C, self, @"openCode");
    add(m, @"Open in Terminal", cmd, @"t", C | S, self, @"openTerminal");
    add(m, @"Reveal in Finder", cmd, @"r", C | S, self, @"openFinder");
    add(m, @"Start Claude Chat", cmd, @"n", C | S, self, @"newChat");
    add(m, @"Open Pull Request", cmd, @"p", C | S, self, @"openPr");
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Free Dependencies…", cmd, bs, C | S, self, @"freeDeps");
    add(m, @"Remove…", cmd, bs, C, self, @"remove");
    holder.submenu = m;

    // Edit
    holder = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    m = [[NSMenu alloc] initWithTitle:@"Edit"];
    add(m, @"Undo", @selector(undo:), @"z", C, nil, nil);
    add(m, @"Redo", @selector(redo:), @"z", C | S, nil, nil);
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Cut", @selector(cut:), @"x", C, nil, nil);
    add(m, @"Copy", @selector(copy:), @"c", C, nil, nil);
    add(m, @"Paste", @selector(paste:), @"v", C, nil, nil);
    add(m, @"Select All", @selector(selectAll:), @"a", C, nil, nil);
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Find", cmd, @"f", C, self, @"find");
    holder.submenu = m;

    // View
    holder = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    m = [[NSMenu alloc] initWithTitle:@"View"];
    add(m, @"Toggle Sidebar", cmd, @"s", C | NSEventModifierFlagControl, self, @"sidebar");
    add(m, @"Toggle Inspector", cmd, @"i", C | NSEventModifierFlagOption, self, @"inspector");
    [m addItem:[NSMenuItem separatorItem]];
    NSMenuItem *gh = add(m, @"Group By", nil, @"", 0, nil, nil);
    NSMenu *g = [[NSMenu alloc] initWithTitle:@"Group By"];
    add(g, @"Ticket", cmd, @"1", C, self, @"group:ticket");
    add(g, @"Repository", cmd, @"2", C, self, @"group:repo");
    add(g, @"Nothing", cmd, @"3", C, self, @"group:none");
    gh.submenu = g;
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Refresh", cmd, @"r", C, self, @"refresh");
    [m addItem:[NSMenuItem separatorItem]];
    add(m, @"Enter Full Screen", @selector(toggleFullScreen:), @"f", C | NSEventModifierFlagControl, nil, nil);
    holder.submenu = m;

    // Window
    holder = [bar addItemWithTitle:@"" action:nil keyEquivalent:@""];
    m = [[NSMenu alloc] initWithTitle:@"Window"];
    add(m, @"Minimize", @selector(performMiniaturize:), @"m", C, nil, nil);
    add(m, @"Zoom", @selector(performZoom:), @"", 0, nil, nil);
    holder.submenu = m;
    NSApp.windowsMenu = m;

    NSApp.mainMenu = bar;
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    self.live = [NSMutableSet set];
    [self buildMenu];

    WKWebViewConfiguration *cfg = [[WKWebViewConfiguration alloc] init];
    [cfg setURLSchemeHandler:self forURLScheme:@"app"];
    WKUserContentController *ucc = [[WKUserContentController alloc] init];
    [ucc addScriptMessageHandler:self name:@"ipc"];
    NSString *shim = @"window.ipc={postMessage:function(m){window.webkit.messageHandlers.ipc.postMessage(m)}};";
    [ucc addUserScript:[[WKUserScript alloc] initWithSource:shim injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
    cfg.userContentController = ucc;

    NSRect frame = NSMakeRect(0, 0, 1240, 780);
    self.window = [[NSWindow alloc] initWithContentRect:frame
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable | NSWindowStyleMaskFullSizeContentView
                                                backing:NSBackingStoreBuffered
                                                  defer:NO];
    self.window.title = @"Worktree Manager";
    self.window.titlebarAppearsTransparent = YES;
    self.window.titleVisibility = NSWindowTitleHidden;
    self.window.minSize = NSMakeSize(860, 520);
    self.window.releasedWhenClosed = NO;
    self.web = [[WKWebView alloc] initWithFrame:frame configuration:cfg];
    self.web.navigationDelegate = self;
    self.web.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.window.contentView = self.web;
    [self.window center];
    [self.web loadRequest:[NSURLRequest requestWithURL:[NSURL URLWithString:@"app://localhost/"]]];
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)app {
    return YES;
}

@end

static bool has_flag(int argc, char **argv, const char *flag) {
    for (int i = 1; i < argc; i++)
        if (strcmp(argv[i], flag) == 0) return true;
    return false;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        signal(SIGPIPE, SIG_IGN);
        // Finder-launched apps get a minimal PATH; git and gh live elsewhere.
        const char *old = getenv("PATH");
        NSString *path = [NSString stringWithFormat:@"/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:%s", old ? old : ""];
        setenv("PATH", path.UTF8String, 1);
        wtm_init();

        if (has_flag(argc, argv, "--state") || has_flag(argc, argv, "--state-only") || has_flag(argc, argv, "--chats-only")) {
            if (!has_flag(argc, argv, "--chats-only")) {
                char *s = wtm_state();
                puts(s);
                free(s);
                if (has_flag(argc, argv, "--sizes")) wtm_wait_sizes();
            }
            if (!has_flag(argc, argv, "--state-only")) {
                char *c = wtm_chats();
                puts(c);
                free(c);
            }
            return 0;
        }

        if (has_flag(argc, argv, "--config")) {
            char *c = wtm_config();
            puts(c);
            free(c);
            return 0;
        }

        if (argc >= 3 && strcmp(argv[1], "--action") == 0) { // exercise an API action from the shell
            int status = 0;
            const char *body = argc > 3 ? argv[3] : "{}";
            char *out = wtm_action(argv[2], body, strlen(body), &status);
            printf("%d %s\n", status, out);
            free(out);
            return status == 200 ? 0 : 1;
        }

        NSString *ui = getenv("WTM_UI") ? @(getenv("WTM_UI")) : [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"index.html"];
        g_index_html = [NSData dataWithContentsOfFile:ui];
        if (!g_index_html) {
            fprintf(stderr, "cannot read %s\n", ui.UTF8String);
            return 1;
        }

        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppDelegate *delegate = [[AppDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
