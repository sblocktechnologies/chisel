/* menu.m: the menu bar and the cheat sheet, made from the user's `shortcuts`
 * file (shortcuts.c), and the Help menu.
 *
 * The menus show keys, they do not handle them: a real key press goes to the
 * surface first, as if there were no menus, and a click on an item presses its
 * key in the surface. Only Cmd-Q belongs to the menu. */
#import <Cocoa/Cocoa.h>
#include "kernel.h"
#include <fcntl.h>

@interface MainMenu : NSMenu
@end
@interface MenuActions : NSObject
@end
@interface Sheet : NSPanel
@end
@interface SheetView : NSView
@end

static NSWindow *window;    /* the terminal */
static Sheet *sheet;        /* the cheat sheet, NULL until it is first shown */
static MenuActions *actions;

static NSString *str(const char *s) { return [NSString stringWithUTF8String:s] ?: @"?"; }

/* ---- the cheat sheet -------------------------------------------------------
 * Sections in two columns, each a list of keys and what they do. */

#define SHEET_WIDTH 900.0
#define MARGIN 28.0
#define KEYS_WIDTH 134.0

/* Draws text wrapped into width, or only measures it. Returns its height. */
static CGFloat put(NSAttributedString *text, CGFloat x, CGFloat y, CGFloat width, bool draw) {
    NSStringDrawingOptions how = NSStringDrawingUsesLineFragmentOrigin | NSStringDrawingUsesFontLeading;
    NSRect r = [text boundingRectWithSize:NSMakeSize(width, 1e4) options:how context:nil];
    if (draw) [text drawWithRect:NSMakeRect(x, y, width, ceil(r.size.height)) options:how context:nil];
    return ceil(r.size.height);
}

static NSAttributedString *styled(NSString *s, bool bold, NSColor *color) {
    NSFont *font = [NSFont monospacedSystemFontOfSize:12 weight:bold ? NSFontWeightSemibold : NSFontWeightRegular];
    return [[NSAttributedString alloc] initWithString:s attributes:@{NSFontAttributeName: font, NSForegroundColorAttributeName: color}];
}

/* The section that starts at list[i]; *end is where the next one starts. */
static CGFloat draw_section(const Shortcut *list, int n, int i, int *end, CGFloat x, CGFloat y, CGFloat width, bool draw) {
    NSColor *accent = [NSColor colorWithSRGBRed:0.88 green:0.54 blue:0.39 alpha:1], *text = [NSColor colorWithWhite:1 alpha:0.75], *dim = [NSColor colorWithWhite:1 alpha:0.42];
    const char *menu = list[i].menu;
    CGFloat top = y;
    y += put(styled(str(menu), true, accent), x, y, width, draw) + 8;
    for (; i < n && !strcmp(list[i].menu, menu); i++) {
        const Shortcut *s = &list[i];
        NSMutableAttributedString *label = [styled(str(s->label), false, text) mutableCopy];
        if (*s->note) [label appendAttributedString:styled([@"  " stringByAppendingString:str(s->note)], false, dim)];
        if (s->gap) y += 8;
        CGFloat keys = put(styled(str(s->keys), false, NSColor.labelColor), x, y, KEYS_WIDTH - 10, draw);
        y += fmax(keys, put(label, x + KEYS_WIDTH, y, width - KEYS_WIDTH, draw)) + 5;
    }
    *end = i;
    return y - top + 20;
}

static CGFloat draw_sheet(bool draw) {
    Shortcut *list;
    int n = shortcuts_read(&list, NULL), next;
    CGFloat width = (SHEET_WIDTH - 3 * MARGIN) / 2, all = 0, x = MARGIN, y = MARGIN, tallest = 0;
    for (int i = 0; i < n; i = next) all += draw_section(list, n, i, &next, 0, 0, width, false);
    for (int i = 0; i < n; i = next) {
        CGFloat h = draw_section(list, n, i, &next, 0, 0, width, false);
        if (x == MARGIN && i && y - MARGIN + h / 2 > all / 2) x += width + MARGIN, y = MARGIN;
        y += draw_section(list, n, i, &next, x, y, width, draw);
        tallest = fmax(tallest, y);
    }
    free(list);
    return tallest + MARGIN - 20;
}

@implementation SheetView
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)r { (void)r; draw_sheet(true); }
@end

@implementation Sheet
- (void)cancelOperation:(id)sender { (void)sender; [self close]; }
- (BOOL)performKeyEquivalent:(NSEvent *)e {
    if (!(e.modifierFlags & NSEventModifierFlagCommand) || ![e.charactersIgnoringModifiers isEqual:@"w"]) return [super performKeyEquivalent:e];
    [self close];
    return YES;
}
@end

static void sheet_update(void) {
    CGFloat height = draw_sheet(false), most = (sheet.screen ?: NSScreen.mainScreen).visibleFrame.size.height * 0.92;
    NSScrollView *scroll = sheet.contentView;
    [scroll.documentView setFrameSize:NSMakeSize(SHEET_WIDTH, height)];
    [scroll.documentView setNeedsDisplay:YES];
    [sheet setContentSize:NSMakeSize(SHEET_WIDTH, most > 200 ? fmin(height, most) : height)];
}

static void sheet_show(void) {
    if (!sheet) {
        sheet = [[Sheet alloc] initWithContentRect:NSMakeRect(0, 0, SHEET_WIDTH, 400) styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                           backing:NSBackingStoreBuffered defer:NO];
        sheet.title = @"Keyboard Shortcuts";
        sheet.releasedWhenClosed = NO;
        sheet.appearance = window.appearance;
        sheet.titlebarAppearsTransparent = YES;
        sheet.backgroundColor = [NSColor colorWithSRGBRed:0.082 green:0.09 blue:0.11 alpha:1];
        NSScrollView *scroll = [NSScrollView new];
        scroll.drawsBackground = NO;
        scroll.hasVerticalScroller = YES;
        scroll.documentView = [SheetView new];
        sheet.contentView = scroll;
        sheet_update();
        [sheet center];
    } else sheet_update();
    if (NSApp.active) [sheet makeKeyAndOrderFront:nil];
    else [sheet orderBack:nil]; /* tests: do not take the focus */
    [(NSScrollView *)sheet.contentView flashScrollers]; /* a long list scrolls */
}

/* ---- the menu bar ---------------------------------------------------------- */

@implementation MainMenu
- (BOOL)performKeyEquivalent:(NSEvent *)e { return [self.itemArray.firstObject.submenu performKeyEquivalent:e]; }
@end

@implementation MenuActions
- (void)press:(NSMenuItem *)item {
    if (NSApp.active && !window.keyWindow) [window makeKeyAndOrderFront:nil]; /* the cheat sheet was in front */
    NSArray<NSNumber *> *key = item.representedObject;
    surface_press(key[0].unsignedIntValue, key[1].unsignedIntValue);
}
- (void)showShortcuts:(id)sender { (void)sender; sheet_show(); }
- (void)showFolder:(id)sender {
    (void)sender;
    [NSWorkspace.sharedWorkspace activateFileViewerSelectingURLs:@[[NSURL fileURLWithPath:str(K.home)]]];
}
- (void)minimize:(id)sender { [window performMiniaturize:sender]; }
- (void)explain:(id)sender {
    (void)sender;
    NSAlert *a = [NSAlert new];
    a.messageText = @"Chisel is a terminal you change by asking.";
    a.informativeText = @"Press ⌘K and tell Claude what you want: a color, a shortcut, tabs. Claude edits the terminal’s own code "
                         "while your shells keep running.\n\nEvery change is checked before it goes live, and Claude can undo it. When a new version "
                         "of Chisel brings something, Update Surface in the Chisel menu adds it and keeps your changes.";
    [a beginSheetModalForWindow:window completionHandler:nil];
}
@end

/* The character AppKit uses for a key, in the order of CHISEL_KEY_ENTER... */
static NSString *equivalent(uint32_t key) {
    static const unichar special[] = {'\r', '\t', '\b', 27, NSDeleteFunctionKey, NSInsertFunctionKey, NSUpArrowFunctionKey, NSDownArrowFunctionKey,
        NSLeftArrowFunctionKey, NSRightArrowFunctionKey, NSHomeFunctionKey, NSEndFunctionKey, NSPageUpFunctionKey, NSPageDownFunctionKey};
    unichar c = key >= CHISEL_KEY_F1 ? (unichar)(NSF1FunctionKey + key - CHISEL_KEY_F1) : key >= CHISEL_KEY_ENTER ? special[key - CHISEL_KEY_ENTER] : (unichar)key;
    return [NSString stringWithCharacters:&c length:1];
}

/* The menu with this title, new or (after the first, Chisel's own) there already. */
static NSMenu *submenu(NSMenu *bar, NSString *title) {
    for (NSInteger i = 1; i < bar.numberOfItems; i++)
        if ([[bar itemAtIndex:i].title isEqual:title]) return [bar itemAtIndex:i].submenu;
    NSMenuItem *item = [bar addItemWithTitle:title action:nil keyEquivalent:@""];
    return item.submenu = [[NSMenu alloc] initWithTitle:title];
}

static void add_shortcut(NSMenu *menu, const Shortcut *s) {
    NSString *title = s->key ? str(s->label) : [NSString stringWithFormat:@"%@: %@", str(s->keys), str(s->label)];
    if (s->gap) [menu addItem:NSMenuItem.separatorItem];
    NSMenuItem *item = [menu addItemWithTitle:title action:s->key ? @selector(press:) : nil keyEquivalent:s->key ? equivalent(s->key) : @""];
    if (s->key) {
        item.target = actions;
        item.representedObject = @[@(s->key), @(s->mods)];
        item.keyEquivalentModifierMask = (s->mods & CHISEL_MOD_SHIFT ? NSEventModifierFlagShift : 0) | (s->mods & CHISEL_MOD_CTRL ? NSEventModifierFlagControl : 0) |
                                         (s->mods & CHISEL_MOD_ALT ? NSEventModifierFlagOption : 0) | (s->mods & CHISEL_MOD_CMD ? NSEventModifierFlagCommand : 0);
        item.allowsAutomaticKeyEquivalentLocalization = NO; /* the surface gets the key the file names */
    }
    if (*s->note) {
        if (@available(macOS 14.4, *)) item.subtitle = str(s->note);
        else item.toolTip = str(s->note);
    }
}

static void add(NSMenu *menu, NSString *title, SEL action, id target) {
    [menu addItemWithTitle:title action:action keyEquivalent:@""].target = target;
}

static void build(void) {
    NSMenu *bar = [MainMenu new], *app = submenu(bar, @"Chisel");
    add(app, @"About Chisel", @selector(orderFrontStandardAboutPanel:), nil);
    [app addItem:NSMenuItem.separatorItem];
    add(app, @"Update Surface…", @selector(updateSurface:), nil); /* app.m */
    add(app, @"Skip This Update", @selector(skipUpdate:), nil);
    [app addItem:NSMenuItem.separatorItem];
    add(app, @"Hide Chisel", @selector(hide:), nil);
    [app addItemWithTitle:@"Quit Chisel" action:@selector(terminate:) keyEquivalent:@"q"];

    Shortcut *list;
    int n = shortcuts_read(&list, NULL);
    for (int i = 0; i < n; i++) add_shortcut(submenu(bar, str(list[i].menu)), &list[i]);
    free(list);

    NSMenu *win = submenu(bar, @"Window"), *help = submenu(bar, @"Help"); /* the file may add to these */
    add(win, @"Minimize", @selector(minimize:), actions); /* for performMiniaturize: AppKit would show Cmd-M, which the surface gets */
    add(win, @"Zoom", @selector(performZoom:), nil);
    add(win, @"Enter Full Screen", @selector(toggleFullScreen:), nil);
    add(help, @"Keyboard Shortcuts", @selector(showShortcuts:), actions);
    add(help, @"Open Chisel Folder", @selector(showFolder:), actions);
    add(help, @"What Is Chisel?", @selector(explain:), actions);
    NSApp.mainMenu = bar;
    NSApp.windowsMenu = win;
    NSApp.helpMenu = help;
}

static void menu_later(void) {
    static bool waiting;
    if (waiting) return;
    waiting = true;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 4), dispatch_get_main_queue(), ^{ waiting = false; menu_update(); });
}

/* Call menu_update again when the file changes (without one: when it may appear). */
static void watch(void) {
    static dispatch_source_t source;
    if (source) dispatch_source_cancel(source);
    char *path = shortcuts_path();
    int fd = open(path, O_EVTONLY | O_CLOEXEC);
    if (fd < 0) fd = open(K.home, O_EVTONLY | O_CLOEXEC);
    free(path);
    if (fd < 0) return;
    source = dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, DISPATCH_VNODE_WRITE | DISPATCH_VNODE_DELETE | DISPATCH_VNODE_RENAME,
                                    dispatch_get_main_queue());
    dispatch_source_set_event_handler(source, ^{ menu_later(); });
    dispatch_source_set_cancel_handler(source, ^{ close(fd); });
    dispatch_resume(source);
}

void menu_init(NSWindow *w) {
    window = w;
    actions = [MenuActions new];
    K.swapped = menu_update; /* also when the first surface starts */
}

void menu_update(void) {
    if ([NSRunLoop.mainRunLoop.currentMode isEqual:NSEventTrackingRunLoopMode]) { menu_later(); return; } /* a menu may be open */
    watch(); /* before reading, so no change is missed */
    build();
    if (sheet.visible) sheet_update();
}

/* ---- for tests: `chisel menus` ------------------------------------------------ */

static void print_menu(Buf *out, NSMenu *menu) {
    [menu update]; /* sets enabled */
    for (NSMenuItem *item in menu.itemArray) {
        if (item.separatorItem) { buf_printf(out, "  --\n"); continue; }
        char keys[64] = "";
        for (uint32_t k = item.keyEquivalent.length ? 1 : 0; k && !*keys; k = k == 127 ? CHISEL_KEY_ENTER : k > CHISEL_KEY_F12 ? 0 : k + 1)
            if ([equivalent(k) isEqual:item.keyEquivalent]) key_symbols(k, 0, keys);
        NSEventModifierFlags f = item.keyEquivalentModifierMask;
        NSString *note = item.toolTip;
        if (@available(macOS 14.4, *)) note = item.subtitle ?: note;
        buf_printf(out, "  %s", item.title.UTF8String);
        if (*keys) buf_printf(out, " [%s%s%s%s%s]", f & NSEventModifierFlagControl ? "⌃" : "", f & NSEventModifierFlagOption ? "⌥" : "",
                              f & NSEventModifierFlagShift ? "⇧" : "", f & NSEventModifierFlagCommand ? "⌘" : "", keys);
        buf_printf(out, "%s%s%s%s\n", note ? " (" : "", note ? note.UTF8String : "", note ? ")" : "", item.enabled ? "" : " (disabled)");
    }
}

/* No arguments: print the live menus. "click" menu item: what a click does.
 * "sheet" file: the cheat sheet, when it is open, as a PNG. */
bool gui_menus(int argc, char **argv, Buf *out) {
    if (!argc) {
        for (NSMenuItem *top in NSApp.mainMenu.itemArray) {
            buf_printf(out, "%s\n", top.title.UTF8String);
            print_menu(out, top.submenu);
        }
        return true;
    }
    if (argc == 3 && !strcmp(argv[0], "click")) {
        NSMenu *menu = [NSApp.mainMenu itemWithTitle:str(argv[1])].submenu;
        NSInteger i = [menu indexOfItemWithTitle:str(argv[2])];
        [menu update];
        if (!menu || i < 0 || ![menu itemAtIndex:i].enabled) return false;
        [menu performActionForItemAtIndex:i];
        return true;
    }
    if (argc != 2 || strcmp(argv[0], "sheet") || !sheet.visible) return false;
    NSView *all = sheet.contentView.superview; /* with the title bar */
    NSBitmapImageRep *image = [all bitmapImageRepForCachingDisplayInRect:all.bounds];
    [all cacheDisplayInRect:all.bounds toBitmapImageRep:image];
    return [[image representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:str(argv[1]) atomically:YES];
}

/* A key press while the cheat sheet is in front. */
bool menu_sheet_key(NSEvent *e) {
    if (!sheet.visible) return false;
    if (![sheet performKeyEquivalent:e]) [sheet sendEvent:e];
    return true;
}
