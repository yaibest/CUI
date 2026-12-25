/* Cocoa backend (macOS 10.13+). NSWindow + NSView with NSTextInputClient
 * for text input, NSOpenGLContext for OpenGL 3.3+ (falls back to a layer
 * backed software path), Retina scaling, pasteboard and cursors.
 * Compile with -fobjc-arc. */
#include "cui_platform.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

@class CUIView;

@interface CUIPlat : NSObject <NSWindowDelegate, NSApplicationDelegate>
@property (nonatomic, strong) NSWindow *window;
@property (nonatomic, strong) CUIView *view;
@property (nonatomic, strong) NSOpenGLContext *gl;
@property (nonatomic, assign) cui_app *app;
@property (nonatomic, assign) cui_cursor cursor;
/* AppKit keeps the size and place a zoomed window returns to to itself: noted while normal */
@property (nonatomic, assign) NSRect normal;      /* content rectangle, screen coordinates */
@property (nonatomic, assign) BOOL holdNormal;    /* zooming: the frames on the way are not normal */
@property (nonatomic, assign) BOOL wasZoomed;     /* the state before a miniaturize */
@property (nonatomic, assign) BOOL fullScreen;    /* in or entering full screen */
@property (nonatomic, assign) CGFloat buttonsEnd; /* custom_titlebar: right edge of the window buttons, 0 none */
- (void)noteNormal;
- (void)placeButtons;
@end

static void *cui__mac_libgl;

double cui__plat_now(void) { return [[NSProcessInfo processInfo] systemUptime]; }
const char *cui__plat_name(void) { return "cocoa"; }

int cui__plat_system_dark(void) {
    if (@available(macOS 10.14, *)) {
        NSAppearance *a = [NSApp effectiveAppearance];
        if (!a) a = [NSAppearance currentAppearance];
        NSAppearanceName n = [a bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
        return [n isEqualToString:NSAppearanceNameDarkAqua] ? 1 : 0;
    }
    return -1;
}

static int cui__mac_mods(NSEventModifierFlags f) {
    int m = 0;
    if (f & NSEventModifierFlagShift) m |= CUI_MOD_SHIFT;
    if (f & NSEventModifierFlagControl) m |= CUI_MOD_CTRL;
    if (f & NSEventModifierFlagOption) m |= CUI_MOD_ALT;
    if (f & NSEventModifierFlagCommand) m |= CUI_MOD_SUPER;
    return m;
}

static cui_key cui__mac_key(NSEvent *e) {
    switch (e.keyCode) {
    case 0x24: case 0x4C: return CUI_KEY_ENTER;
    case 0x30: return CUI_KEY_TAB;
    case 0x31: return CUI_KEY_SPACE;
    case 0x33: return CUI_KEY_BACKSPACE;
    case 0x35: return CUI_KEY_ESCAPE;
    case 0x75: return CUI_KEY_DELETE;
    case 0x7B: return CUI_KEY_LEFT;
    case 0x7C: return CUI_KEY_RIGHT;
    case 0x7D: return CUI_KEY_DOWN;
    case 0x7E: return CUI_KEY_UP;
    case 0x73: return CUI_KEY_HOME;
    case 0x77: return CUI_KEY_END;
    case 0x74: return CUI_KEY_PAGE_UP;
    case 0x79: return CUI_KEY_PAGE_DOWN;
    case 0x7A: return CUI_KEY_F1; case 0x78: return CUI_KEY_F2; case 0x63: return CUI_KEY_F3;
    case 0x76: return CUI_KEY_F4; case 0x60: return CUI_KEY_F5; case 0x61: return CUI_KEY_F6;
    case 0x62: return CUI_KEY_F7; case 0x64: return CUI_KEY_F8; case 0x65: return CUI_KEY_F9;
    case 0x6D: return CUI_KEY_F10; case 0x67: return CUI_KEY_F11; case 0x6F: return CUI_KEY_F12;
    default: break;
    }
    NSString *s = e.charactersIgnoringModifiers;
    if (s.length == 0) return CUI_KEY_NONE;
    unichar c = [s.lowercaseString characterAtIndex:0];
    if (c >= 'a' && c <= 'z') return (cui_key)(CUI_KEY_A + (c - 'a'));
    if (c >= '0' && c <= '9') return (cui_key)(CUI_KEY_0 + (c - '0'));
    switch (c) {
    case '-': return CUI_KEY_MINUS;
    case '=': return CUI_KEY_EQUAL;
    case ',': return CUI_KEY_COMMA;
    case '.': return CUI_KEY_PERIOD;
    case '/': return CUI_KEY_SLASH;
    case '[': return CUI_KEY_LEFT_BRACKET;
    case ']': return CUI_KEY_RIGHT_BRACKET;
    case '\\': return CUI_KEY_BACKSLASH;
    default: return CUI_KEY_NONE;
    }
}

@interface CUIView : NSView <NSTextInputClient>
@property (nonatomic, assign) cui_app *app;
@property (nonatomic, assign) NSUInteger markedLength;   /* UTF-16 units of the composition, 0 when none */
@property (nonatomic, strong) NSTrackingArea *tracking;
@property (nonatomic, assign) NSRect caret;   /* the focused text field's caret in view points, for the input method */
@property (nonatomic, strong) NSEvent *lastDown;   /* the last left press, for cui_app_drag_window */
@end

/* the system cursor for a cui_cursor */
static NSCursor *cui__mac_cursor(cui_cursor c) {
    switch (c) {
    case CUI_CURSOR_HAND: return [NSCursor pointingHandCursor];
    case CUI_CURSOR_TEXT: return [NSCursor IBeamCursor];
    case CUI_CURSOR_RESIZE_EW: return [NSCursor resizeLeftRightCursor];
    case CUI_CURSOR_RESIZE_NS: return [NSCursor resizeUpDownCursor];
    case CUI_CURSOR_MOVE: return [NSCursor openHandCursor];
    case CUI_CURSOR_NOT_ALLOWED: return [NSCursor operationNotAllowedCursor];
    default: return [NSCursor arrowCursor];
    }
}

@implementation CUIView
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
/* custom_titlebar: the view fills the title bar's band; AppKit would move the window on a press there
 * that moves a little, over the app's own buttons too (and unzoom a zoomed window). The app moves it
 * where it says (cui_app_drag_window), nowhere else */
- (BOOL)mouseDownCanMoveWindow { return NO; }
- (BOOL)wantsUpdateLayer { return YES; }

- (void)updateTrackingAreas {
    if (self.tracking) [self removeTrackingArea:self.tracking];
    self.tracking = [[NSTrackingArea alloc] initWithRect:self.bounds
                                                 options:NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved |
                                                         NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect | NSTrackingCursorUpdate
                                                   owner:self userInfo:nil];
    [self addTrackingArea:self.tracking];
    [super updateTrackingAreas];
}

- (void)mouseAt:(NSEvent *)e {
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    cui_input_mouse_move(self.app->ui, (float)p.x, (float)p.y);
}
- (void)mouseMoved:(NSEvent *)e { [self mouseAt:e]; }

/* files dragged from Finder */
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info {
    NSPoint p = [self convertPoint:[info draggingLocation] fromView:nil];
    cui_input_file_hover(self.app->ui, true, (float)p.x, (float)p.y);
    return NSDragOperationCopy;
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info { return [self draggingUpdated:info]; }
- (void)draggingExited:(id<NSDraggingInfo>)info { (void)info; cui_input_file_hover(self.app->ui, false, 0, 0); }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    NSPoint p = [self convertPoint:[info draggingLocation] fromView:nil];
    NSArray<NSURL *> *urls = [[info draggingPasteboard] readObjectsForClasses:@[ [NSURL class] ]
                                                                      options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
    const char *paths[64];
    int n = 0;
    for (NSURL *u in urls) {
        if (n >= 64) break;
        if (u.fileSystemRepresentation) paths[n++] = u.fileSystemRepresentation;
    }
    cui_input_file_drop(self.app->ui, paths, n, (float)p.x, (float)p.y);
    return n > 0;
}
- (void)mouseDragged:(NSEvent *)e { [self mouseAt:e]; }
- (void)rightMouseDragged:(NSEvent *)e { [self mouseAt:e]; }
- (void)otherMouseDragged:(NSEvent *)e { [self mouseAt:e]; }
- (void)mouseEntered:(NSEvent *)e {
    /* outside the view AppKit may have shown another cursor (a window edge's, the window buttons'):
     * the one remembered is no longer on screen, so the next frame's is set even if it is the same */
    ((__bridge CUIPlat *)self.app->plat).cursor = CUI_CURSOR_COUNT;
    [self mouseAt:e];
}
- (void)mouseExited:(NSEvent *)e { (void)e; if (!cui_mouse_down(self.app->ui, CUI_MOUSE_LEFT)) cui_input_mouse_leave(self.app->ui); }
- (void)mouseDown:(NSEvent *)e { self.lastDown = e; [self mouseAt:e]; cui_input_mouse_button(self.app->ui, CUI_MOUSE_LEFT, true); }
- (void)mouseUp:(NSEvent *)e { [self mouseAt:e]; cui_input_mouse_button(self.app->ui, CUI_MOUSE_LEFT, false); }
- (void)rightMouseDown:(NSEvent *)e { [self mouseAt:e]; cui_input_mouse_button(self.app->ui, CUI_MOUSE_RIGHT, true); }
- (void)rightMouseUp:(NSEvent *)e { [self mouseAt:e]; cui_input_mouse_button(self.app->ui, CUI_MOUSE_RIGHT, false); }
- (void)otherMouseDown:(NSEvent *)e { [self mouseAt:e]; cui_input_mouse_button(self.app->ui, CUI_MOUSE_MIDDLE, true); }
- (void)otherMouseUp:(NSEvent *)e { [self mouseAt:e]; cui_input_mouse_button(self.app->ui, CUI_MOUSE_MIDDLE, false); }

- (void)scrollWheel:(NSEvent *)e {
    float dx = (float)e.scrollingDeltaX, dy = (float)e.scrollingDeltaY;
    if (e.hasPreciseScrollingDeltas) { dx /= 44.0f; dy /= 44.0f; }
    cui_input_scroll(self.app->ui, dx, dy);
}

/* AppKit asks for the cursor when the pointer comes in (and would show the arrow): the app's */
- (void)cursorUpdate:(NSEvent *)e {
    (void)e;
    cui_cursor c = ((__bridge CUIPlat *)self.app->plat).cursor;
    [cui__mac_cursor(c < CUI_CURSOR_COUNT ? c : CUI_CURSOR_ARROW) set];
}

- (void)keyDown:(NSEvent *)e {
    cui_key k = cui__mac_key(e);
    int mods = cui__mac_mods(e.modifierFlags);
    if (self.app->key_hook && !self.markedLength && self.app->key_hook(self.app->key_hook_user, e.keyCode, true, mods)) return;
    /* while the input method composes, Enter, Backspace, arrows and Esc are its own */
    if (self.markedLength) { [self interpretKeyEvents:@[ e ]]; return; }
    if (k) cui_input_key(self.app->ui, k, true, mods);
    if (!(mods & (CUI_MOD_SUPER | CUI_MOD_CTRL))) [self interpretKeyEvents:@[ e ]];
}
- (void)keyUp:(NSEvent *)e {
    cui_key k = cui__mac_key(e);
    if (self.app->key_hook && self.app->key_hook(self.app->key_hook_user, e.keyCode, false, cui__mac_mods(e.modifierFlags))) return;
    if (k) cui_input_key(self.app->ui, k, false, cui__mac_mods(e.modifierFlags));
}
- (void)flagsChanged:(NSEvent *)e {
    if (self.app->key_hook) {
        /* a modifier key on its own: down when its flag is now set (Caps Lock: its state) */
        NSEventModifierFlags f = e.modifierFlags, bit = 0;
        switch (e.keyCode) {
        case 56: case 60: bit = NSEventModifierFlagShift; break;
        case 59: case 62: bit = NSEventModifierFlagControl; break;
        case 58: case 61: bit = NSEventModifierFlagOption; break;
        case 55: case 54: bit = NSEventModifierFlagCommand; break;
        case 57: bit = NSEventModifierFlagCapsLock; break;
        case 63: bit = NSEventModifierFlagFunction; break;
        default: break;
        }
        if (bit && self.app->key_hook(self.app->key_hook_user, e.keyCode, (f & bit) != 0, cui__mac_mods(f))) return;
    }
    /* modifiers alone: forward state with no key */
    cui_input_key(self.app->ui, CUI_KEY_NONE, false, cui__mac_mods(e.modifierFlags));
}
- (BOOL)performKeyEquivalent:(NSEvent *)e {
    /* let Cmd shortcuts reach the UI (copy, paste, select all...) except the app menu ones */
    if ((e.modifierFlags & NSEventModifierFlagCommand) && e.type == NSEventTypeKeyDown) {
        NSString *c = e.charactersIgnoringModifiers.lowercaseString;
        if ([c isEqualToString:@"q"] || [c isEqualToString:@"w"] || [c isEqualToString:@"m"] || [c isEqualToString:@"h"]) return [super performKeyEquivalent:e];
        [self keyDown:e];
        return YES;
    }
    return [super performKeyEquivalent:e];
}

/* NSTextInputClient */
- (void)insertText:(id)string replacementRange:(NSRange)r {
    (void)r;
    NSString *s = [string isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString *)string string] : (NSString *)string;
    const char *utf8 = s.UTF8String;
    self.markedLength = 0;
    if (utf8) cui_input_text(self.app->ui, utf8);
}
- (void)doCommandBySelector:(SEL)sel { (void)sel; }
/* The composition is drawn by the focused text field (cui_input_preedit);
 * the caret goes where the input method's selection starts. */
- (void)setMarkedText:(id)s selectedRange:(NSRange)a replacementRange:(NSRange)b {
    (void)b;
    NSString *str = [s isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString *)s string] : (NSString *)s;
    self.markedLength = str.length;
    NSUInteger at = a.location == NSNotFound || a.location > str.length ? str.length : a.location;
    const char *before = [str substringToIndex:at].UTF8String;
    cui_input_preedit(self.app->ui, str.UTF8String, before ? (int)strlen(before) : -1);
}
- (void)unmarkText {
    self.markedLength = 0;
    cui_input_preedit(self.app->ui, NULL, 0);
}
- (NSRange)selectedRange { return NSMakeRange(NSNotFound, 0); }
- (NSRange)markedRange { return self.markedLength ? NSMakeRange(0, self.markedLength) : NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return self.markedLength > 0; }
- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)a { (void)r; (void)a; return nil; }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)a {
    (void)r; (void)a;
    NSRect local = NSIsEmptyRect(self.caret) ? NSMakeRect(0, 0, 1, 1) : self.caret;
    return [self.window convertRectToScreen:[self convertRect:local toView:nil]];
}
- (NSUInteger)characterIndexForPoint:(NSPoint)p { (void)p; return NSNotFound; }
@end

/* An empty application-defined event, posted to end a wait in nextEventMatchingMask:
 * that has no event of its own to return (a quit from the Dock or by Apple event). */
static void cui__mac_wake(void) {
    NSEvent *wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                      timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0];
    [NSApp postEvent:wake atStart:NO];
}

@implementation CUIPlat
- (BOOL)windowShouldClose:(NSWindow *)w { (void)w; self.app->running = false; return NO; }
/* Quit from the menu, Cmd-Q, the Dock or AppleScript ends cui_app_run (or makes cui_app_frame
 * return false) the way closing the window does, so the code after it runs. AppKit's default
 * would call exit() from inside the event loop. SDL2 and GLFW answer the same way. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    (void)sender;
    self.app->running = false;
    self.app->quit_asked = true;
    cui__mac_wake();
    return NSTerminateCancel;
}
/* The Dock icon clicked while the window is hidden (cui_app_hide): shown again */
- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender hasVisibleWindows:(BOOL)visible {
    (void)sender;
    if (!visible && !self.window.isVisible) [self.window makeKeyAndOrderFront:nil];
    return YES;
}
- (void)noteNormal {
    if (self.holdNormal) {
        if (self.window.isZoomed) self.holdNormal = NO;
        return;
    }
    if (!self.window.isZoomed && !self.window.isMiniaturized) self.normal = [self.window contentRectForFrameRect:self.window.frame];
}
- (BOOL)windowShouldZoom:(NSWindow *)w toFrame:(NSRect)frame {
    (void)frame;
    if (!w.isZoomed) {
        self.normal = [w contentRectForFrameRect:w.frame];
        self.holdNormal = YES;
    }
    return YES;
}
- (void)windowDidMove:(NSNotification *)n { (void)n; [self noteNormal]; }
- (void)windowWillMiniaturize:(NSNotification *)n { (void)n; self.wasZoomed = self.window.isZoomed; }
/* custom_titlebar: AppKit puts the window buttons back after a resize, an
 * appearance or title change and full screen, so they are placed again then.
 * They are centered in the app's bar; the container's bottom edge goes to the
 * bar's bottom (AppKit may keep its own height, the buttons sit relative to the
 * bottom edge either way). The placement follows Winc's TrafficLights
 * (https://github.com/DEEIX-AI/Winc, crates/winc-app/src/macos/window.rs, Apache-2.0). */
- (void)placeButtons {
    cui_app *app = self.app;
    if (!app->desc.custom_titlebar || self.fullScreen) { self.buttonsEnd = 0; return; }
    NSButton *b[3] = { [self.window standardWindowButton:NSWindowCloseButton], [self.window standardWindowButton:NSWindowMiniaturizeButton],
                       [self.window standardWindowButton:NSWindowZoomButton] };
    if (!b[0] || !b[1] || !b[2]) { self.buttonsEnd = 0; return; }
    NSView *container = b[0].superview;
    while (container && ![NSStringFromClass([container class]) hasSuffix:@"TitlebarContainerView"]) container = container.superview;
    CGFloat z = cui_zoom(app->ui), bar = app->desc.titlebar_height * z, left = app->desc.titlebar_buttons_left * z;   /* the app's points, zoomed */
    if (container && bar > 0) {
        NSRect f = container.frame;
        f.size.height = bar;
        f.origin.y = self.window.frame.size.height - bar;
        container.frame = f;
    }
    CGFloat spacing = b[1].frame.origin.x - b[0].frame.origin.x, end = 0;
    for (int i = 0; i < 3; i++) {
        NSRect f = b[i].frame;
        NSPoint o = f.origin;
        if (left > 0) o.x = left + i * spacing;
        if (bar > 0) o.y = round((bar - f.size.height) / 2);
        [b[i] setFrameOrigin:o];
        end = o.x + f.size.width;
    }
    if (end != self.buttonsEnd) { self.buttonsEnd = end; cui_request_redraw(app->ui); }
}
- (void)windowWillEnterFullScreen:(NSNotification *)n { (void)n; self.fullScreen = YES; self.buttonsEnd = 0; cui_request_redraw(self.app->ui); }
- (void)windowDidExitFullScreen:(NSNotification *)n { (void)n; self.fullScreen = NO; [self placeButtons]; }
- (void)windowDidResize:(NSNotification *)n {
    (void)n;
    [self noteNormal];
    [self placeButtons];
    if (self.gl) [self.gl update];
    cui_request_redraw(self.app->ui);
    if (self.window.inLiveResize) cui__app_live_frame(self.app);
}
- (void)windowDidChangeBackingProperties:(NSNotification *)n { (void)n; if (self.gl) [self.gl update]; cui_request_redraw(self.app->ui); }
- (void)windowDidBecomeKey:(NSNotification *)n { (void)n; cui_input_focus(self.app->ui, true); }
- (void)windowDidResignKey:(NSNotification *)n { (void)n; cui_input_focus(self.app->ui, false); }
/* Covered by other windows, minimized, hidden, on another space or behind the lock screen. The notification may come
 * without an event, so a loop asleep in nextEventMatchingMask: is woken for the frame. */
- (void)windowDidChangeOcclusionState:(NSNotification *)n {
    (void)n;
    bool visible = (self.window.occlusionState & NSWindowOcclusionStateVisible) != 0;
    if (visible == cui_window_visible(self.app->ui)) return;
    cui_input_visible(self.app->ui, visible);
    cui__mac_wake();
}
@end

static CUIPlat *cui__p(cui_app *app) { return (__bridge CUIPlat *)app->plat; }

/* CUI calls this every frame a text field has focus, with the caret in window
 * points, top-left origin, the same space as the flipped view. The input method
 * reads it back through firstRectForCharacterRange and is told when it moves. */
static void cui__mac_text_input_rect(void *user, cui_rect caret) {
    cui_app *app = user;
    CUIView *v = cui__p(app).view;
    NSRect r = NSMakeRect(caret.x, caret.y, caret.w < 1 ? 1 : caret.w, caret.h < 1 ? 1 : caret.h);
    if (NSEqualRects(r, v.caret)) return;
    v.caret = r;
    [v.inputContext invalidateCharacterCoordinates];
}

static void cui__mac_set_cursor(void *user, cui_cursor c) {
    cui_app *app = user;
    CUIPlat *p = cui__p(app);
    if (p.cursor == c) return;
    p.cursor = c;
    [cui__mac_cursor(c) set];
}

static void cui__mac_set_clip(void *user, const char *utf8) {
    (void)user;
    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb setString:[NSString stringWithUTF8String:utf8] forType:NSPasteboardTypeString];
}

static const char *cui__mac_get_clip(void *user) {
    cui_app *app = user;
    NSString *s = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
    if (!s) return NULL;
    cui__app_set_clipboard_cache(app, s.UTF8String);
    return app->clipboard;
}

static void cui__mac_menu(void) {
    NSMenu *bar = [[NSMenu alloc] init];
    NSMenuItem *appItem = [[NSMenuItem alloc] init];
    [bar addItem:appItem];
    NSMenu *appMenu = [[NSMenu alloc] init];
    NSString *name = [[NSProcessInfo processInfo] processName];
    [appMenu addItemWithTitle:[@"Hide " stringByAppendingString:name] action:@selector(hide:) keyEquivalent:@"h"];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:[@"Quit " stringByAppendingString:name] action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:appMenu];
    NSMenuItem *winItem = [[NSMenuItem alloc] init];
    [bar addItem:winItem];
    NSMenu *winMenu = [[NSMenu alloc] initWithTitle:@"Window"];
    [winMenu addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [winMenu addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    [winItem setSubmenu:winMenu];
    [NSApp setMainMenu:bar];
    [NSApp setWindowsMenu:winMenu];
}

/* Placements count y down from the top of the main screen, AppKit up from its bottom. */
static CGFloat cui__mac_main_top(void) { return NSScreen.screens.count ? NSScreen.screens[0].frame.size.height : 0; }

bool cui__plat_init(cui_app *app) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        /* a hidden window (tests) keeps the app out of the Dock and the app switcher */
        [NSApp setActivationPolicy:app->desc.hidden ? NSApplicationActivationPolicyAccessory : NSApplicationActivationPolicyRegular];
        if (![NSApp mainMenu]) cui__mac_menu();
        [NSApp finishLaunching];
        CUIPlat *p = [[CUIPlat alloc] init];
        p.app = app;
        p.cursor = CUI_CURSOR_ARROW;
        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
        if (!app->desc.fixed_size) style |= NSWindowStyleMaskResizable;
        if (app->desc.custom_titlebar) style |= NSWindowStyleMaskFullSizeContentView;
        NSRect frame = NSMakeRect(0, 0, app->desc.width, app->desc.height);
        NSWindow *w = [[NSWindow alloc] initWithContentRect:frame styleMask:style backing:NSBackingStoreBuffered defer:NO];
        w.releasedWhenClosed = NO;
        if (app->desc.custom_titlebar) {
            w.titlebarAppearsTransparent = YES;
            w.titleVisibility = NSWindowTitleHidden;
        }
        w.title = [NSString stringWithUTF8String:app->title];
        w.contentMinSize = NSMakeSize(app->desc.min_width, app->desc.min_height);
        w.acceptsMouseMovedEvents = YES;
        w.delegate = p;
        if (!NSApp.delegate) NSApp.delegate = p;   /* an app that set its own delegate keeps it */
        cui_color bg = app->ui->theme.colors[CUI_TOKEN_BACKGROUND];
        w.backgroundColor = [NSColor colorWithSRGBRed:bg.r / 255.0 green:bg.g / 255.0 blue:bg.b / 255.0 alpha:1];
        if (@available(macOS 10.14, *)) {
            w.appearance = [NSAppearance appearanceNamed:app->desc.theme == CUI_THEME_DARK ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        }
        const cui_window_placement *pl = app->desc.placement;
        BOOL placed = NO;
        if (pl && pl->has_position) {
            NSRect content = NSMakeRect(pl->x, cui__mac_main_top() - pl->y - app->desc.height, app->desc.width, app->desc.height);
            NSRect outer = [w frameRectForContentRect:content];
            NSRect caption = NSMakeRect(outer.origin.x, NSMaxY(content), outer.size.width, NSMaxY(outer) - NSMaxY(content));
            for (NSScreen *screen in NSScreen.screens)
                if (NSIntersectsRect(screen.visibleFrame, caption)) placed = YES;
            if (placed) [w setFrame:outer display:NO];
        }
        if (!placed) [w center];
        CUIView *v = [[CUIView alloc] initWithFrame:frame];
        v.app = app;
        v.wantsBestResolutionOpenGLSurface = YES;
        w.contentView = v;
        [v registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
        [w makeFirstResponder:v];
        p.window = w;
        p.view = v;
        p.normal = [w contentRectForFrameRect:w.frame];
        [p placeButtons];
        app->plat = (__bridge_retained void *)p;
        cui_platform_iface pi;
        memset(&pi, 0, sizeof pi);
        pi.user = app;
        pi.set_clipboard = cui__mac_set_clip;
        pi.get_clipboard = cui__mac_get_clip;
        pi.set_cursor = cui__mac_set_cursor;
        pi.set_text_input_rect = cui__mac_text_input_rect;
        cui_set_platform(app->ui, &pi);
    }
    return true;
}

void cui__plat_show(cui_app *app) {
    CUIPlat *p = cui__p(app);
    [p.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    const cui_window_placement *pl = app->desc.placement;
    if (pl && pl->state == CUI_WINDOW_MAXIMIZED && !p.window.isZoomed) [p.window zoom:nil];
}

void cui__plat_shutdown(cui_app *app) {
    if (!app->plat) return;
    CUIPlat *p = (__bridge_transfer CUIPlat *)app->plat;
    app->plat = NULL;
    if (p.gl) { [NSOpenGLContext clearCurrentContext]; p.gl = nil; }
    p.window.delegate = nil;
    if (NSApp.delegate == p) NSApp.delegate = nil;
    [p.window close];
    p.window = nil;
    p.view = nil;
}

bool cui__plat_gl_create(cui_app *app, bool vsync) {
    CUIPlat *p = cui__p(app);
    NSOpenGLPixelFormatAttribute attrs[] = {
        NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core,
        NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8,
        NSOpenGLPFADoubleBuffer, NSOpenGLPFAAccelerated, 0
    };
    NSOpenGLPixelFormat *pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:attrs];
    if (!pf) {
        NSOpenGLPixelFormatAttribute soft[] = { NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core, NSOpenGLPFADoubleBuffer, 0 };
        pf = [[NSOpenGLPixelFormat alloc] initWithAttributes:soft];
    }
    if (!pf) return false;
    NSOpenGLContext *ctx = [[NSOpenGLContext alloc] initWithFormat:pf shareContext:nil];
    if (!ctx) return false;
    GLint interval = vsync ? 1 : 0;
    [ctx setValues:&interval forParameter:NSOpenGLContextParameterSwapInterval];
    [ctx setView:p.view];
    [ctx makeCurrentContext];
    p.gl = ctx;
    return true;
}

void *cui__plat_gl_proc(const char *name) {
    if (!cui__mac_libgl) cui__mac_libgl = dlopen("/System/Library/Frameworks/OpenGL.framework/OpenGL", RTLD_LAZY | RTLD_LOCAL);
    return cui__mac_libgl ? dlsym(cui__mac_libgl, name) : NULL;
}

void cui__plat_gl_swap(cui_app *app) {
    CUIPlat *p = cui__p(app);
    [p.gl flushBuffer];
}

void cui__plat_present(cui_app *app, const void *bgra, int w, int h, int stride) {
    CUIPlat *p = cui__p(app);
    @autoreleasepool {
        CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef ctx = CGBitmapContextCreate((void *)bgra, (size_t)w, (size_t)h, 8, (size_t)stride, cs,
                                                 kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
        CGImageRef img = ctx ? CGBitmapContextCreateImage(ctx) : NULL;
        if (!p.view.wantsLayer) p.view.wantsLayer = YES;
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        p.view.layer.contents = (__bridge id)img;
        p.view.layer.contentsScale = p.window.backingScaleFactor;
        [CATransaction commit];
        if (img) CGImageRelease(img);
        if (ctx) CGContextRelease(ctx);
        CGColorSpaceRelease(cs);
    }
}

void cui__plat_metrics(cui_app *app, float *w, float *h, float *scale, int *fb_w, int *fb_h) {
    CUIPlat *p = cui__p(app);
    NSRect b = p.view.bounds;
    float s = (float)p.window.backingScaleFactor;
    const char *env = getenv("CUI_SCALE");
    if (env) { float e = (float)atof(env); if (e > 0.25f && e < 8) s = e; }
    *w = (float)b.size.width;
    *h = (float)b.size.height;
    *scale = s;
    *fb_w = (int)(b.size.width * s + 0.5);
    *fb_h = (int)(b.size.height * s + 0.5);
}

void cui__plat_set_title(cui_app *app, const char *title) {
    cui__p(app).window.title = [NSString stringWithUTF8String:title];
    [cui__p(app) placeButtons];
}

void cui__plat_drag_window(cui_app *app) {
    CUIPlat *p = cui__p(app);
    NSEvent *e = p.view.lastDown;
    if (!e) return;
    [p.window performWindowDragWithEvent:e];
    /* the drag ate the release: the press must not stay down in CUI */
    cui_input_mouse_button(app->ui, CUI_MOUSE_LEFT, false);
    p.view.lastDown = nil;
}

void cui__plat_titlebar_double_click(cui_app *app) {
    NSWindow *w = cui__p(app).window;
    NSString *act = [[NSUserDefaults standardUserDefaults] stringForKey:@"AppleActionOnDoubleClick"];
    if ([act isEqualToString:@"Minimize"]) [w performMiniaturize:nil];
    else if (![act isEqualToString:@"None"]) [w performZoom:nil];
}

float cui__plat_titlebar_buttons_end(cui_app *app) { return (float)cui__p(app).buttonsEnd; }

void cui__plat_zoom_changed(cui_app *app) {
    CUIPlat *p = cui__p(app);
    float z = cui_zoom(app->ui);
    p.window.contentMinSize = NSMakeSize(app->desc.min_width * z, app->desc.min_height * z);
    [p placeButtons];
}

static NSArray *cui__mac_clip_file_urls(void) {
    return [[NSPasteboard generalPasteboard] readObjectsForClasses:@[ [NSURL class] ] options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
}

unsigned char *cui__plat_clipboard_image_raw(cui_app *app, size_t max_bytes, size_t *len, int *format) {
    (void)app;
    *len = 0;
    @autoreleasepool {
        if (cui__mac_clip_file_urls().count) return NULL;   /* files (Finder puts their icons beside them) */
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        NSData *d = [pb dataForType:NSPasteboardTypePNG];
        *format = CUI_CLIP_PNG;
        if (!d) { d = [pb dataForType:NSPasteboardTypeTIFF]; *format = CUI_CLIP_TIFF; }   /* screenshots, Preview */
        if (!d.length || d.length > max_bytes) { *format = CUI_CLIP_NONE; return NULL; }
        unsigned char *out = malloc(d.length);
        if (!out) { *format = CUI_CLIP_NONE; return NULL; }
        memcpy(out, d.bytes, d.length);
        *len = d.length;
        return out;
    }
}

unsigned char *cui__plat_image_png(int format, const unsigned char *data, size_t n, size_t max_bytes, size_t *len) {
    *len = 0;
    if (format != CUI_CLIP_TIFF) return NULL;
    @autoreleasepool {   /* (NSBitmapImageRep works off the main thread: no window, no view) */
        NSData *tiff = [NSData dataWithBytesNoCopy:(void *)data length:n freeWhenDone:NO];
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:tiff];
        NSData *d = rep ? [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] : nil;
        if (!d.length || d.length > max_bytes) return NULL;
        unsigned char *out = malloc(d.length);
        if (!out) return NULL;
        memcpy(out, d.bytes, d.length);
        *len = d.length;
        return out;
    }
}

char *cui__plat_clipboard_files(cui_app *app) {
    (void)app;
    @autoreleasepool {
        NSMutableString *s = [NSMutableString string];
        for (NSURL *u in cui__mac_clip_file_urls())
            if (u.isFileURL && u.path) [s appendFormat:@"%@\n", u.path];
        if (!s.length) return NULL;
        const char *utf8 = s.UTF8String;
        size_t n = strlen(utf8);
        char *out = malloc(n + 1);
        if (out) memcpy(out, utf8, n + 1);
        return out;
    }
}

char *cui__plat_clipboard_html(cui_app *app, size_t max_bytes) {
    (void)app;
    @autoreleasepool {
        NSData *d = [NSPasteboard.generalPasteboard dataForType:NSPasteboardTypeHTML];
        if (!d.length || d.length > max_bytes || memchr(d.bytes, 0, d.length)) return NULL;
        char *out = malloc(d.length + 1);
        if (out) { memcpy(out, d.bytes, d.length); out[d.length] = 0; }
        return out;
    }
}

void cui__plat_set_size(cui_app *app, int w, int h) {
    [cui__p(app).window setContentSize:NSMakeSize(w, h)];
}

void *cui__plat_native(cui_app *app) { return (__bridge void *)cui__p(app).window; }

/* custom_titlebar: AppKit takes a double click anywhere in the titlebar's band as one on the title bar
 * and zooms the window, even over the app's own buttons there (two quick clicks on two of them do it).
 * The app decides what a double click in that band does (cui_app_titlebar_double_click on its empty
 * parts), so such a press, its drags and its release go to the view, not through the window. */
static BOOL cui__mac_titlebar_double(cui_app *app, NSEvent *e) {
    static BOOL held;   /* a press taken from AppKit: its drags and release follow it */
    CUIPlat *p = cui__p(app);
    if (!app->desc.custom_titlebar || p.fullScreen || !p.view || e.window != p.window) return NO;
    if (held && (e.type == NSEventTypeLeftMouseDragged || e.type == NSEventTypeLeftMouseUp)) {
        if (e.type == NSEventTypeLeftMouseDragged) [p.view mouseDragged:e];
        else { [p.view mouseUp:e]; held = NO; }
        return YES;
    }
    if (e.type != NSEventTypeLeftMouseDown || e.clickCount < 2) return NO;
    NSWindow *w = p.window;
    CGFloat band = w.frame.size.height - w.contentLayoutRect.size.height;   /* the titlebar's height */
    NSPoint at = e.locationInWindow;
    CGFloat from_top = w.contentView.frame.size.height - at.y;
    if (band <= 0 || from_top < 0 || from_top > band || at.x < p.buttonsEnd) return NO;   /* the window buttons keep theirs */
    [p.view mouseDown:e];
    held = YES;
    return YES;
}

void cui__plat_wait(cui_app *app, double timeout) {
    @autoreleasepool {
        NSDate *until = timeout < 0 ? [NSDate distantFuture] : [NSDate dateWithTimeIntervalSinceNow:timeout];
        NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:until inMode:NSDefaultRunLoopMode dequeue:YES];
        while (e) {
            if (e.type == NSEventTypeApplicationDefined) app->woken = true;
            if (!cui__mac_titlebar_double(app, e)) [NSApp sendEvent:e];
            e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES];
        }
        [NSApp updateWindows];
        if (app->desc.follow_system_theme) {
            int dark = cui__plat_system_dark();
            if (dark >= 0) cui_set_theme(app->ui, dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
        }
    }
}

void cui__plat_minimize(cui_app *app) { [cui__p(app).window miniaturize:nil]; }
void cui__plat_toggle_fullscreen(cui_app *app) { [cui__p(app).window toggleFullScreen:nil]; }
bool cui__plat_is_fullscreen(cui_app *app) { return (cui__p(app).window.styleMask & NSWindowStyleMaskFullScreen) != 0; }

void cui__plat_restore(cui_app *app) {
    NSWindow *w = cui__p(app).window;
    if (w.isMiniaturized) [w deminiaturize:nil];
    else if (w.isZoomed) [w zoom:nil];
}

void cui__plat_hide(cui_app *app) { [cui__p(app).window orderOut:nil]; }

void cui__plat_activate(cui_app *app) {
    NSWindow *w = cui__p(app).window;
    [NSApp activateIgnoringOtherApps:YES];
    if (w.isMiniaturized) [w deminiaturize:nil];
    [w makeKeyAndOrderFront:nil];
}

cui_window_state cui__plat_window_state(cui_app *app) {
    NSWindow *w = cui__p(app).window;
    return w.isMiniaturized ? CUI_WINDOW_MINIMIZED : w.isZoomed ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
}

void cui__plat_set_position(cui_app *app, int x, int y) {
    NSWindow *w = cui__p(app).window;
    NSRect content = [w contentRectForFrameRect:w.frame];
    content.origin = NSMakePoint(x, cui__mac_main_top() - y - content.size.height);
    [w setFrameOrigin:[w frameRectForContentRect:content].origin];
}

void cui__plat_placement(cui_app *app, cui_window_placement *out) {
    CUIPlat *p = cui__p(app);
    NSRect r = p.normal;
    bool maximized = p.window.isZoomed || (p.window.isMiniaturized && p.wasZoomed);
    out->state = maximized ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
    out->x = (int)lround(r.origin.x);
    out->y = (int)lround(cui__mac_main_top() - NSMaxY(r));
    out->width = (int)lround(r.size.width);
    out->height = (int)lround(r.size.height);
    out->has_position = true;
}

#pragma clang diagnostic pop

bool cui__plat_present_part(cui_app *app, const void *bgra, int w, int h, int stride, int x, int y, int pw, int ph) {
    (void)app; (void)bgra; (void)w; (void)h; (void)stride; (void)x; (void)y; (void)pw; (void)ph;
    return false;   /* the whole buffer is shown each time */
}

double cui__plat_refresh_hz(cui_app *app) {
    NSScreen *s = cui__p(app).window.screen;
    if (s && [s respondsToSelector:NSSelectorFromString(@"maximumFramesPerSecond")])   /* macOS 12 and later */
        return [[s valueForKey:@"maximumFramesPerSecond"] doubleValue];
    return 0;
}

void cui__plat_gl_release(cui_app *app) { (void)app; }   /* not used: these keep OpenGL */

void cui__plat_maximize(cui_app *app) {
    CUIPlat *p = cui__p(app);
    if (!p || !p.window) return;
    if (!p.window.isZoomed)
        [p.window zoom:nil];
}
