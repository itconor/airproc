// AirProc.app: a small menu-bar program around the processor.
//
// The processor itself (Contents/Helpers/airproc) is a command-line program
// with a web page.  A Mac app needs something that lives in the menu bar,
// can be quit, and is what macOS asks about for the microphone.  This starts
// the processor, opens its page, starts it again if it stops, and stops it
// on Quit.  The processor's output goes to ~/Library/Logs/AirProc.log.
#import <Cocoa/Cocoa.h>

@interface AppDelegate : NSObject <NSApplicationDelegate>
@property (strong) NSStatusItem* item;
@property (strong) NSTask* engine;
@property (strong) NSDate* started;
@property BOOL quitting;
@end

@implementation AppDelegate

// Options given to the app itself (open -a AirProc --args --port 8741 ...) go
// on to the processor.  With any, the page is not opened at start.
- (NSArray<NSString*>*)extraArgs {
    NSMutableArray* a = [NSMutableArray array];
    NSArray<NSString*>* all = [[NSProcessInfo processInfo] arguments];
    for (NSUInteger i = 1; i < all.count; ++i) {
        NSString* s = all[i];
        if ([s hasPrefix:@"-psn_"]) continue;                                   // what the Finder adds on old systems
        if ([s hasPrefix:@"-NS"] || [s hasPrefix:@"-Apple"]) { ++i; continue; }    // Cocoa's own settings, each with a value
        [a addObject:s];
    }
    return a;
}

- (int)port {
    NSArray<NSString*>* a = [self extraArgs];
    for (NSUInteger i = 0; i + 1 < a.count; ++i) if ([a[i] isEqualToString:@"--port"] && a[i + 1].intValue > 0) return a[i + 1].intValue;
    return 8740;
}

- (void)openPage:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL URLWithString:[NSString stringWithFormat:@"http://127.0.0.1:%d/", [self port]]]];
}

- (void)showLog:(id)sender {
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:[self logPath]]];
}

- (NSString*)logPath {
    return [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Logs/AirProc.log"];
}

- (void)startEngine:(BOOL)open {
    NSBundle* b = [NSBundle mainBundle];
    NSString* helpers = [[b bundlePath] stringByAppendingPathComponent:@"Contents/Helpers"];
    NSTask* t = [[NSTask alloc] init];
    t.executableURL = [NSURL fileURLWithPath:[helpers stringByAppendingPathComponent:@"airproc"]];
    NSMutableArray* args = [NSMutableArray arrayWithObjects:@"--web", [[b resourcePath] stringByAppendingPathComponent:@"web"], nil];
    NSArray* extra = [self extraArgs];
    [args addObjectsFromArray:extra];
    if (open && extra.count == 0) [args addObject:@"--open"];
    t.arguments = args;
    NSString* log = [self logPath];
    NSFileManager* fm = [NSFileManager defaultManager];
    NSDictionary* at = [fm attributesOfItemAtPath:log error:nil];
    if (!at || [at fileSize] > 5 * 1024 * 1024) [fm createFileAtPath:log contents:nil attributes:nil];     // start afresh past 5 MB
    NSFileHandle* out = [NSFileHandle fileHandleForWritingAtPath:log];
    [out seekToEndOfFile];
    if (out) { t.standardOutput = out; t.standardError = out; }
    t.standardInput = [NSFileHandle fileHandleWithNullDevice];
    __weak AppDelegate* me = self;
    t.terminationHandler = ^(NSTask* done) {
        dispatch_async(dispatch_get_main_queue(), ^{ [me engineStopped:done]; });
    };
    self.started = [NSDate date];
    self.engine = t;
    NSError* err = nil;
    if (![t launchAndReturnError:&err]) {
        self.engine = nil;
        NSAlert* a = [[NSAlert alloc] init];
        a.messageText = @"AirProc could not be started";
        a.informativeText = err.localizedDescription ?: @"The processor inside the app is missing.";
        [a runModal];
        [NSApp terminate:nil];
    }
}

- (void)engineStopped:(NSTask*)done {
    if (self.quitting || done != self.engine) return;
    NSTimeInterval ran = -[self.started timeIntervalSinceNow];
    int status = done.terminationStatus;
    self.engine = nil;
    // Another copy was running already: the processor has shown its page and left.
    if (ran < 8 && status == 0) { [NSApp terminate:nil]; return; }
    if (ran < 8) {
        NSAlert* a = [[NSAlert alloc] init];
        a.messageText = @"AirProc stopped as soon as it started";
        a.informativeText = @"The log says why: choose Show log.";
        [a addButtonWithTitle:@"Show log"];
        [a addButtonWithTitle:@"Quit"];
        [NSApp activateIgnoringOtherApps:YES];
        if ([a runModal] == NSAlertFirstButtonReturn) [self showLog:nil];
        [NSApp terminate:nil];
        return;
    }
    // It had been running: a station must come back by itself.
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
        if (!self.quitting && !self.engine) [self startEngine:NO];
    });
}

- (void)applicationDidFinishLaunching:(NSNotification*)n {
    self.item = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    NSImage* img = [NSImage imageWithSystemSymbolName:@"waveform" accessibilityDescription:@"AirProc"];
    if (img) { img.template = YES; self.item.button.image = img; } else self.item.button.title = @"AirProc";
    self.item.button.toolTip = @"AirProc is running";
    NSMenu* m = [[NSMenu alloc] init];
    NSString* ver = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
    NSMenuItem* head = [m addItemWithTitle:[NSString stringWithFormat:@"AirProc %@ is running", ver ?: @""] action:nil keyEquivalent:@""];
    head.enabled = NO;
    [m addItem:[NSMenuItem separatorItem]];
    [[m addItemWithTitle:@"Open the AirProc page" action:@selector(openPage:) keyEquivalent:@""] setTarget:self];
    [[m addItemWithTitle:@"Show log" action:@selector(showLog:) keyEquivalent:@""] setTarget:self];
    [m addItem:[NSMenuItem separatorItem]];
    [m addItemWithTitle:@"Quit AirProc (stops the audio)" action:@selector(terminate:) keyEquivalent:@"q"];
    self.item.menu = m;
    [self startEngine:YES];
}

// Opened again from the Dock, Finder or Spotlight while running: show the page.
- (BOOL)applicationShouldHandleReopen:(NSApplication*)app hasVisibleWindows:(BOOL)flag {
    [self openPage:nil];
    return NO;
}

- (void)applicationWillTerminate:(NSNotification*)n {
    self.quitting = YES;
    NSTask* t = self.engine;
    if (t && t.running) {
        [t terminate];
        NSDate* by = [NSDate dateWithTimeIntervalSinceNow:3];
        while (t.running && [by timeIntervalSinceNow] > 0) [NSThread sleepForTimeInterval:0.05];
        if (t.running) kill(t.processIdentifier, SIGKILL);
    }
}

@end

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        NSApplication* app = [NSApplication sharedApplication];
        AppDelegate* d = [[AppDelegate alloc] init];
        app.delegate = d;
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        // Stopped from outside (log-out, kill): quit properly, so the processor is not left running without its app.
        static dispatch_source_t sources[2];
        int sigs[2] = {SIGTERM, SIGINT};
        for (int i = 0; i < 2; ++i) {
            signal(sigs[i], SIG_IGN);
            sources[i] = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)sigs[i], 0, dispatch_get_main_queue());
            dispatch_source_set_event_handler(sources[i], ^{ [NSApp terminate:nil]; });
            dispatch_resume(sources[i]);
        }
        [app run];
    }
    return 0;
}
