/* app.m: the window, input, and when to draw. */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include "kernel.h"

bool metal_init(CAMetalLayer *layer);
bool metal_draw(bool with_layout);
void menu_init(NSWindow *window); /* menu.m */
bool menu_sheet_key(NSEvent *e);

@interface ChiselView : NSView <NSTextInputClient>
@end
@interface ChiselApp : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

static NSWindow *window;
static ChiselView *view;
static bool safe_mode;

/* ---- frame pacing ---------------------------------------------------------
 * Idle: the first request draws at once, so a key press reaches the next
 * refresh. Busy: the display link draws at most once per refresh. It pauses
 * after a few refreshes with nothing to do. */

static CADisplayLink *refresh;
static bool visible, queued;
static int idle_ticks;

static void draw_if_wanted(void) {
    if (!K.frame_wanted) return;
    idle_ticks = 0;
    frame_run();
    if (visible) refresh.paused = NO;
}

static void gui_wake(void) {
    if (queued || (visible && !refresh.paused)) return; /* the next tick draws */
    queued = true;
    /* A hidden window needs no pixels: draw rarely, just to keep state fresh. */
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, visible ? 0 : NSEC_PER_SEC / 4), dispatch_get_main_queue(), ^{
        queued = false;
        draw_if_wanted();
    });
}

static void gui_present(void) {
    if (visible && !metal_draw(view.inLiveResize)) request_frame();
}

/* ---- key translation ------------------------------------------------------ */

static uint32_t mods_of(NSEventModifierFlags f) {
    return (f & NSEventModifierFlagShift ? CHISEL_MOD_SHIFT : 0u) | (f & NSEventModifierFlagControl ? CHISEL_MOD_CTRL : 0u) |
           (f & NSEventModifierFlagOption ? CHISEL_MOD_ALT : 0u) | (f & NSEventModifierFlagCommand ? CHISEL_MOD_CMD : 0u);
}

static uint32_t special_key(unsigned short code) {
    static const uint32_t map[128] = {
        [36] = CHISEL_KEY_ENTER, [76] = CHISEL_KEY_ENTER, [48] = CHISEL_KEY_TAB, [51] = CHISEL_KEY_BACKSPACE,
        [53] = CHISEL_KEY_ESCAPE, [117] = CHISEL_KEY_DELETE, [114] = CHISEL_KEY_INSERT, [126] = CHISEL_KEY_UP,
        [125] = CHISEL_KEY_DOWN, [123] = CHISEL_KEY_LEFT, [124] = CHISEL_KEY_RIGHT, [115] = CHISEL_KEY_HOME,
        [119] = CHISEL_KEY_END, [116] = CHISEL_KEY_PAGEUP, [121] = CHISEL_KEY_PAGEDOWN, [122] = CHISEL_KEY_F1,
        [120] = CHISEL_KEY_F2, [99] = CHISEL_KEY_F3, [118] = CHISEL_KEY_F4, [96] = CHISEL_KEY_F5, [97] = CHISEL_KEY_F6,
        [98] = CHISEL_KEY_F7, [100] = CHISEL_KEY_F8, [101] = CHISEL_KEY_F9, [109] = CHISEL_KEY_F10,
        [103] = CHISEL_KEY_F11, [111] = CHISEL_KEY_F12};
    return code < 128 ? map[code] : 0;
}

static uint32_t first_char(NSString *s) {
    uint32_t c = 0;
    if (s.length)
        [s.lowercaseString getBytes:&c maxLength:4 usedLength:NULL encoding:NSUTF32LittleEndianStringEncoding
                            options:0 range:NSMakeRange(0, s.length) remainingRange:NULL];
    return c;
}

static uint32_t key_of(NSEvent *e) {
    uint32_t k = special_key(e.keyCode);
    if (k) return k;
    k = first_char([e charactersByApplyingModifiers:0]);
    if (!k) k = first_char(e.charactersIgnoringModifiers);
    /* Cyrillic, Greek and similar layouts: shortcuts use the Latin letter on the key. */
    if (k > 127 && e.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) {
        uint32_t latin = first_char([e charactersByApplyingModifiers:NSEventModifierFlagCommand]);
        if (latin && latin < 128) k = latin;
    }
    return k;
}

/* ---- the view -------------------------------------------------------------- */

@implementation ChiselView {
    NSMutableString *_typed;   /* collects insertText during keyDown */
    BOOL _command;             /* the input system passed the key back to us */
    NSString *_marked;         /* text being composed (dead key, IME) */
}

- (CALayer *)makeBackingLayer {
    CAMetalLayer *l = [CAMetalLayer layer];
    l.contentsGravity = kCAGravityTopLeft;
    return l;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)isOpaque { return self.window.opaque; }
- (void)resetCursorRects { [self addCursorRect:self.bounds cursor:NSCursor.IBeamCursor]; }

- (void)layoutChanged {
    CGFloat scale = self.window.backingScaleFactor;
    NSSize px = [self convertSizeToBacking:self.bounds.size];
    int w = (int)px.width, h = (int)px.height;
    if (w < 1 || h < 1 || !scale || (w == K.width && h == K.height && (float)scale == K.scale)) return;
    CAMetalLayer *l = (CAMetalLayer *)self.layer;
    l.contentsScale = scale;
    l.drawableSize = CGSizeMake(w, h);
    surface_resize(w, h, (float)scale);
    if (self.inLiveResize) draw_if_wanted();
}
- (void)setFrameSize:(NSSize)size { [super setFrameSize:size]; [self layoutChanged]; }
- (void)viewDidChangeBackingProperties { [super viewDidChangeBackingProperties]; [self layoutChanged]; }
- (void)viewDidEndLiveResize { [super viewDidEndLiveResize]; request_frame(); }

- (void)tick:(CADisplayLink *)l {
    if (K.frame_wanted) draw_if_wanted();
    else if (++idle_ticks > 3) l.paused = YES;
}

/* Keys. Command and Control combinations go straight to the surface. Others
 * pass through the macOS input system, which may compose text. */

- (BOOL)performKeyEquivalent:(NSEvent *)e {
    uint32_t mods = mods_of(e.modifierFlags);
    if (e.type != NSEventTypeKeyDown || self.window.firstResponder != self || !(mods & (CHISEL_MOD_CMD | CHISEL_MOD_CTRL)))
        return [super performKeyEquivalent:e];
    uint32_t key = key_of(e);
    if (key == 'q' && mods == CHISEL_MOD_CMD) return NO; /* the menu quits */
    surface_key(key, mods, NULL, e.isARepeat);
    return YES;
}

- (void)keyDown:(NSEvent *)e {
    uint32_t mods = mods_of(e.modifierFlags), key = key_of(e);
    BOOL composing = self.hasMarkedText;
    uint32_t direct = CHISEL_MOD_CMD | CHISEL_MOD_CTRL | (K.option_as_meta ? CHISEL_MOD_ALT : 0u); /* no dead keys */
    if (!composing && (special_key(e.keyCode) || mods & direct)) {
        surface_key(key, mods, NULL, e.isARepeat);
        return;
    }
    _typed = [NSMutableString new];
    _command = NO;
    [self interpretKeyEvents:@[e]];
    NSString *typed = _typed;
    _typed = nil;
    if (typed.length && composing) surface_key(0, 0, typed.UTF8String, 0);
    else if (typed.length) surface_key(key, mods, typed.UTF8String, e.isARepeat);
    /* Not used up by composition: pass the key itself on. */
    if (_command || (!typed.length && !composing && !self.hasMarkedText)) surface_key(key, mods, NULL, e.isARepeat);
}

- (void)insertText:(id)s replacementRange:(NSRange)r {
    (void)r;
    NSString *text = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
    _marked = nil;
    if (_typed) [_typed appendString:text];
    else surface_key(0, 0, text.UTF8String, 0); /* emoji picker, dictation */
}
- (void)doCommandBySelector:(SEL)sel { (void)sel; _command = YES; }
- (void)setMarkedText:(id)s selectedRange:(NSRange)sel replacementRange:(NSRange)r {
    (void)sel; (void)r;
    NSString *text = [s isKindOfClass:NSAttributedString.class] ? [s string] : s;
    _marked = text.length ? [text copy] : nil;
}
- (void)unmarkText { _marked = nil; }
- (BOOL)hasMarkedText { return _marked != nil; }
- (NSRange)markedRange { return _marked ? NSMakeRange(0, _marked.length) : NSMakeRange(NSNotFound, 0); }
- (NSRange)selectedRange { return NSMakeRange(0, 0); }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r; (void)a;
    return nil;
}
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return NSNotFound; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r; (void)a; /* at the caret; macOS asks again for every composition */
    CGFloat s = self.window.backingScaleFactor;
    NSRect caret = NSMakeRect(K.caret_x / s, K.caret_y / s, 1, K.caret_h / s);
    return [self.window convertRectToScreen:[self convertRect:caret toView:nil]];
}

/* Mouse, in backing pixels. */

- (void)mouse:(NSEvent *)e type:(int)type button:(int)button {
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    CGFloat s = self.window.backingScaleFactor;
    ChiselMouse m = {.type = type, .button = button, .x = (float)(p.x * s), .y = (float)(p.y * s),
                    .mods = mods_of(e.modifierFlags)};
    if (type == CHISEL_MOUSE_DOWN) m.clicks = (int)e.clickCount;
    if (type == CHISEL_MOUSE_SCROLL) {
        CGFloat unit = e.hasPreciseScrollingDeltas ? s : 16 * s; /* wheels report lines */
        m.dx = (float)(e.scrollingDeltaX * unit);
        m.dy = (float)(e.scrollingDeltaY * unit);
        if (!m.dx && !m.dy) return;
    }
    GUARD("mouse", K.surface->mouse(&m));
}
static int other_button(NSEvent *e) { return (int)e.buttonNumber; } /* 2 is the middle one */
- (void)mouseDown:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_DOWN button:0]; }
- (void)mouseUp:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_UP button:0]; }
- (void)mouseDragged:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_DRAG button:0]; }
- (void)rightMouseDown:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_DOWN button:1]; }
- (void)rightMouseUp:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_UP button:1]; }
- (void)rightMouseDragged:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_DRAG button:1]; }
- (void)otherMouseDown:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_DOWN button:other_button(e)]; }
- (void)otherMouseUp:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_UP button:other_button(e)]; }
- (void)otherMouseDragged:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_DRAG button:other_button(e)]; }
- (void)mouseMoved:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_MOVE button:0]; }
- (void)scrollWheel:(NSEvent *)e { [self mouse:e type:CHISEL_MOUSE_SCROLL button:0]; }

@end

bool gui_keycode(int code, uint32_t mods) {
    CGEventRef cg = CGEventCreateKeyboardEvent(NULL, (CGKeyCode)code, true);
    CGEventSetFlags(cg, (mods & CHISEL_MOD_SHIFT ? kCGEventFlagMaskShift : 0) | (mods & CHISEL_MOD_CTRL ? kCGEventFlagMaskControl : 0) |
                            (mods & CHISEL_MOD_ALT ? kCGEventFlagMaskAlternate : 0) | (mods & CHISEL_MOD_CMD ? kCGEventFlagMaskCommand : 0));
    NSEvent *e = [NSEvent eventWithCGEvent:cg];
    CFRelease(cg);
    if (!e) return false;
    [view.inputContext activate]; /* macOS turns it off while the window lacks focus */
    if (menu_sheet_key(e)) return true;
    /* AppKit's order: the window, the menus, then a plain key press. */
    if (![window performKeyEquivalent:e] && ![NSApp.mainMenu performKeyEquivalent:e]) [view keyDown:e];
    return true;
}

/* ---- host functions that need Cocoa ---------------------------------------- */

static NSString *str(const char *s) { return (s ? [NSString stringWithUTF8String:s] : nil) ?: @""; }
static void gui_title(const char *s) { window.title = str(s); }
/* The window (and so the title bar) takes the surface's clear color, alpha included. */
void app_backdrop(uint32_t c) {
    window.opaque = (c & 255) == 255;
    window.backgroundColor = [NSColor colorWithSRGBRed:(c >> 24) / 255.0 green:(c >> 16 & 255) / 255.0
                                                  blue:(c >> 8 & 255) / 255.0 alpha:(c & 255) / 255.0];
    [window invalidateShadow];
}
static void gui_clip_set(const char *s) {
    [NSPasteboard.generalPasteboard clearContents];
    [NSPasteboard.generalPasteboard setString:str(s) forType:NSPasteboardTypeString];
}
static char *gui_clip_get(void) {
    const char *s = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString].UTF8String;
    return s ? strdup(s) : NULL;
}
static void gui_open_url(const char *s) {
    /* Terminal output is untrusted: web and mail links open, files are only shown in Finder. */
    NSURL *url = [NSURL URLWithString:str(s)];
    if ([@[@"http", @"https", @"mailto"] containsObject:url.scheme.lowercaseString ?: @""]) [NSWorkspace.sharedWorkspace openURL:url];
    else if (url.fileURL) [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[url]];
}
static void gui_bell(void) { NSBeep(); }
static void gui_quit(void) { dispatch_async(dispatch_get_main_queue(), ^{ [NSApp terminate:nil]; }); }

/* ---- the app ---------------------------------------------------------------- */

@implementation ChiselApp
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    (void)n;
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 900, 600)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                   NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                           backing:NSBackingStoreBuffered defer:NO];
    window.title = @"Chisel";
    window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    window.backgroundColor = NSColor.blackColor;
    window.titlebarAppearsTransparent = YES;
    window.releasedWhenClosed = NO;
    window.restorable = NO;
    window.tabbingMode = NSWindowTabbingModeDisallowed;
    window.contentMinSize = NSMakeSize(200, 120);
    window.delegate = self;
    [window center];
    [window setFrameAutosaveName:@"main"];

    view = [[ChiselView alloc] initWithFrame:window.contentLayoutRect];
    view.wantsLayer = YES;
    view.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever; /* we present, AppKit does not */
    if (!metal_init((CAMetalLayer *)view.layer)) { fprintf(stderr, "chisel: Metal is not available\n"); exit(1); }
    window.contentView = view;
    [window makeFirstResponder:view];
    [view addTrackingArea:[[NSTrackingArea alloc]
        initWithRect:NSZeroRect options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
               owner:view userInfo:nil]];
    refresh = [view displayLinkWithTarget:view selector:@selector(tick:)];
    refresh.paused = YES;
    [refresh addToRunLoop:NSRunLoop.mainRunLoop forMode:NSRunLoopCommonModes];
    [view layoutChanged];

    menu_init(window);
    K.wake = gui_wake;
    K.present = gui_present;
    surface_start(safe_mode);
    agent_find();
    const char *bg = getenv("CHISEL_BACKGROUND"); /* tests: do not take the focus */
    if (bg && !strcmp(bg, "front")) [window orderFrontRegardless];
    else if (bg) [window orderBack:nil];
    else {
        [window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
}
- (void)updateSurface:(id)sender { (void)sender; update_with_claude(NULL); }
- (void)skipUpdate:(id)sender {
    (void)sender;
    update("--skip", ^(int code, const char *text) { surface_notice(code ? CHISEL_NOTICE_ERROR : CHISEL_NOTICE_INFO, "%.300s", text); });
}
- (BOOL)validateMenuItem:(NSMenuItem *)item {
    BOOL ready = update_available() && !reload_busy() && !agent_running();
    if (item.action == @selector(updateSurface:)) return ready;
    if (item.action == @selector(skipUpdate:)) return ready && !update_merging();
    return YES;
}
- (void)windowDidChangeOcclusionState:(NSNotification *)n {
    (void)n;
    visible = window.occlusionState & NSWindowOcclusionStateVisible;
    if (!visible) refresh.paused = YES;
    if (visible || K.frame_wanted) { K.frame_wanted = false; request_frame(); }
}
- (void)setFocus:(bool)f { K.focused = f; GUARD("focus", K.surface->focus(f)); }
- (void)windowDidBecomeKey:(NSNotification *)n { (void)n; [self setFocus:true]; }
- (void)windowDidResignKey:(NSNotification *)n { (void)n; [self setFocus:false]; }
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { (void)a; return YES; }
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)a { (void)a; return YES; }
- (void)applicationWillTerminate:(NSNotification *)n {
    (void)n;
    GUARD("shutdown", K.surface->shutdown());
    agent_stop();
    pty_hangup_all();
    control_stop();
}
@end

int gui_main(bool safe) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        safe_mode = safe || NSEvent.modifierFlags & NSEventModifierFlagShift;
        [NSUserDefaults.standardUserDefaults registerDefaults:@{
            @"ApplePressAndHoldEnabled": @NO,         /* holding a key repeats it */
            @"NSApplicationCrashOnExceptions": @YES,  /* so the guard sees them; unwinding would skip it */
        }];
        setenv("CHISEL_HOME", K.home, 1);
        guard_install(10);
        home_setup();
        if (!control_start()) {
            fprintf(stderr, "chisel: already running with %s\n", K.home);
            return 1;
        }
        K.host.set_title = gui_title;
        K.host.clipboard_set = gui_clip_set;
        K.host.clipboard_get = gui_clip_get;
        K.host.open_url = gui_open_url;
        K.host.bell = gui_bell;
        K.host.quit = gui_quit;
        for (int i = 0; i < 2; i++) { /* a polite kill quits like Cmd-Q */
            int sig = i ? SIGINT : SIGTERM;
            signal(sig, SIG_IGN);
            static dispatch_source_t src[2];
            src[i] = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)sig, 0, dispatch_get_main_queue());
            dispatch_source_set_event_handler(src[i], ^{ [NSApp terminate:nil]; });
            dispatch_resume(src[i]);
        }
        static ChiselApp *delegate;
        delegate = [ChiselApp new];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        NSApp.delegate = delegate;
        [NSApp run];
    }
    return 0;
}
