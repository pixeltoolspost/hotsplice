// SPDX-License-Identifier: GPL-3.0-only
#import <AppKit/AppKit.h>

@interface HotspliceApp : NSObject <NSApplicationDelegate>
@property(nonatomic, strong) NSWindow *window;
@end

@implementation HotspliceApp
- (void)openScript:(NSString *)name {
    NSURL *script = [NSBundle.mainBundle.executableURL.URLByDeletingLastPathComponent
        URLByAppendingPathComponent:[name stringByAppendingPathExtension:@"command"]];
    NSURL *terminal = [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"com.apple.Terminal"];
    if (!script || !terminal) {
        NSAlert *alert = [NSAlert new];
        alert.messageText = @"Hot/Splice couldn’t open Terminal.";
        alert.informativeText = @"Install the app in Applications and try again.";
        [alert runModal];
        return;
    }
    [NSWorkspace.sharedWorkspace openURLs:@[script] withApplicationAtURL:terminal
                            configuration:[NSWorkspaceOpenConfiguration configuration]
                        completionHandler:^(NSRunningApplication *app, NSError *error) {
        (void)app;
        if (!error) return;
        dispatch_async(dispatch_get_main_queue(), ^{
            NSAlert *alert = [NSAlert new];
            alert.messageText = @"Hot/Splice couldn’t open Terminal.";
            alert.informativeText = error.localizedDescription;
            [alert runModal];
        });
    }];
}

- (void)guided:(id)sender {
    (void)sender;
    [self openScript:@"Guided"];
}

- (void)terminalSetup:(id)sender {
    (void)sender;
    [self openScript:@"Enable Terminal Commands"];
}

- (void)removeTerminalSetup:(id)sender {
    (void)sender;
    [self openScript:@"Remove Terminal Commands"];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    NSMenu *menu = [NSMenu new];
    NSMenuItem *appMenu = [NSMenuItem new];
    [menu addItem:appMenu];
    appMenu.submenu = [NSMenu new];
    [appMenu.submenu addItemWithTitle:@"Remove Terminal Commands" action:@selector(removeTerminalSetup:) keyEquivalent:@""].target = self;
    [appMenu.submenu addItem:[NSMenuItem separatorItem]];
    [appMenu.submenu addItemWithTitle:@"Quit Hot/Splice" action:@selector(terminate:) keyEquivalent:@"q"];
    NSApp.mainMenu = menu;

    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 324, 124)
                                              styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                backing:NSBackingStoreBuffered defer:NO];
    self.window.releasedWhenClosed = NO;
    self.window.title = @"Hot/Splice";
    NSStackView *actions = [NSStackView stackViewWithViews:@[
        [NSButton buttonWithTitle:@"Open Guided Repair" target:self action:@selector(guided:)],
        [NSButton buttonWithTitle:@"Enable Terminal Commands" target:self action:@selector(terminalSetup:)]
    ]];
    actions.orientation = NSUserInterfaceLayoutOrientationVertical;
    actions.spacing = 8;
    actions.translatesAutoresizingMaskIntoConstraints = NO;
    [self.window.contentView addSubview:actions];
    [NSLayoutConstraint activateConstraints:@[
        [actions.centerXAnchor constraintEqualToAnchor:self.window.contentView.centerXAnchor],
        [actions.centerYAnchor constraintEqualToAnchor:self.window.contentView.centerYAnchor]
    ]];
    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
    [self guided:nil];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication *)app hasVisibleWindows:(BOOL)visible {
    (void)app;
    if (!visible) [self.window makeKeyAndOrderFront:nil];
    return YES;
}
@end

int main(void) {
    @autoreleasepool {
        NSApplication *app = NSApplication.sharedApplication;
        __attribute__((objc_precise_lifetime)) HotspliceApp *delegate = [HotspliceApp new];
        app.delegate = delegate;
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        [app run];
    }
    return 0;
}
