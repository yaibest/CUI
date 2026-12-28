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
@property (nonatomic, strong) NSVisualEffectView *material;   /* under the view, while a backdrop has one */
@property (nonatomic, assign) cui_app *app;
@property (nonatomic, assign) cui_cursor cursor;
/* AppKit keeps the size and place a zoomed window returns to to itself: noted while normal */
@property (nonatomic, assign) NSRect normal;      /* content rectangle, screen coordinates */
@property (nonatomic, assign) BOOL holdNormal;    /* zooming: the frames on the way are not normal */
@property (nonatomic, assign) BOOL wasZoomed;     /* the state before a miniaturize or a fullscreen */
@property (nonatomic, assign) CGFloat buttonsEnd; /* title_bar: right edge of the window buttons in the view, 0 while they are hidden */
@property (nonatomic, assign) cui_theme_mode theme;     /* what the window last got of the app's theme */
@property (nonatomic, assign) cui_color background;
/* AppKit animates into and out of fullscreen and ignores requests meanwhile */
@property (nonatomic, assign) BOOL animating;
@property (nonatomic, assign) BOOL wantsFull;     /* where the animation goes, or where to go after it */
@property (nonatomic, assign) int failures;       /* times in a row AppKit did not carry out a fullscreen change */
- (void)noteNormal;
- (void)placeButtons;
- (BOOL)zoomed;
- (BOOL)isFull;
@end

@interface CUIWindow : NSWindow
@end
@implementation CUIWindow
- (void)layoutIfNeeded {
    [super layoutIfNeeded];
    if ([self.delegate isKindOfClass:[CUIPlat class]]) [(CUIPlat *)self.delegate placeButtons];
}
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
    case ';': return CUI_KEY_SEMICOLON;
    case '\'': return CUI_KEY_APOSTROPHE;
    case '\\': return CUI_KEY_BACKSLASH;
    case '`': return CUI_KEY_GRAVE;
    default: return CUI_KEY_NONE;
    }
}

@interface CUIView : NSView <NSTextInputClient>
@property (nonatomic, assign) cui_app *app;   /* NULL once the app is destroyed: AppKit can still send events that were under way */
@property (nonatomic, assign) NSUInteger markedLength;   /* UTF-16 units of the composition, 0 when none */
@property (nonatomic, strong) NSTrackingArea *tracking;
@property (nonatomic, assign) NSRect caret;   /* the focused text field's caret in view points, for the input method */
@property (nonatomic, strong) NSEvent *lastDown;   /* the last left press, for cui_app_drag_window */
@property (nonatomic, assign) BOOL captionDown;   /* the second press of a double click on the app's title bar */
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
- (BOOL)wantsUpdateLayer { return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }   /* under a hidden title bar AppKit would drag the window by the controls too */

/* On the empty part of the app's own title bar, which moves the window. */
- (BOOL)onCaption:(NSEvent *)e {
    if (!self.app || !self.app->title_bar || cui__plat_is_fullscreen(self.app)) return NO;
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    return cui_title_bar_hit_test(self.app->ui, (float)p.x, (float)p.y) == CUI_TITLE_BAR_CAPTION;
}
/* What the user chose for a double click on a title bar: zoom, minimize or nothing. */
- (void)captionDoubleClicked {
    NSString *action = [[NSUserDefaults standardUserDefaults] stringForKey:@"AppleActionOnDoubleClick"];
    if ([action isEqualToString:@"Minimize"]) [self.window miniaturize:nil];
    else if (![action isEqualToString:@"None"] && !self.app->desc.fixed_size) [self.window zoom:nil];
}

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
    if (!self.app) return;
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    cui_input_mouse_move(self.app->ui, (float)p.x, (float)p.y);
}
- (void)mouseMoved:(NSEvent *)e { [self mouseAt:e]; }

/* files dragged from Finder */
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info {
    if (!self.app) return NSDragOperationNone;
    NSPoint p = [self convertPoint:[info draggingLocation] fromView:nil];
    cui_input_file_hover(self.app->ui, true, (float)p.x, (float)p.y);
    return NSDragOperationCopy;
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info { return [self draggingUpdated:info]; }
- (void)draggingExited:(id<NSDraggingInfo>)info { (void)info; if (self.app) cui_input_file_hover(self.app->ui, false, 0, 0); }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    if (!self.app) return NO;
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
    if (self.app) ((__bridge CUIPlat *)self.app->plat).cursor = CUI_CURSOR_COUNT;
    [self mouseAt:e];
}
- (void)mouseExited:(NSEvent *)e { (void)e; if (self.app && !cui_mouse_down(self.app->ui, CUI_MOUSE_LEFT)) cui_input_mouse_leave(self.app->ui); }
- (void)button:(cui_mouse_button)b down:(bool)down event:(NSEvent *)e {
    [self mouseAt:e];
    if (self.app) cui_input_mouse_button(self.app->ui, b, down);
}
- (void)mouseDown:(NSEvent *)e {
    self.lastDown = e;
    [self mouseAt:e];
    self.captionDown = NO;
    if ([self onCaption:e]) {
        if (e.clickCount == 2) self.captionDown = YES;   /* acts on release, as the system's title bar */
        else [self.window performWindowDragWithEvent:e];
        return;
    }
    [self button:CUI_MOUSE_LEFT down:true event:e];
}
- (void)mouseUp:(NSEvent *)e {
    [self button:CUI_MOUSE_LEFT down:false event:e];
    if (self.captionDown && [self onCaption:e]) [self captionDoubleClicked];
    self.captionDown = NO;
}
- (void)rightMouseDown:(NSEvent *)e { [self button:CUI_MOUSE_RIGHT down:true event:e]; }
- (void)rightMouseUp:(NSEvent *)e { [self button:CUI_MOUSE_RIGHT down:false event:e]; }
- (void)otherMouseDown:(NSEvent *)e { [self button:CUI_MOUSE_MIDDLE down:true event:e]; }
- (void)otherMouseUp:(NSEvent *)e { [self button:CUI_MOUSE_MIDDLE down:false event:e]; }

- (void)scrollWheel:(NSEvent *)e {
    if (!self.app) return;
    float dx = (float)e.scrollingDeltaX, dy = (float)e.scrollingDeltaY;
    if (e.hasPreciseScrollingDeltas) { dx /= 44.0f; dy /= 44.0f; }
    /* the event of the lift itself still belongs to the fingers */
    const bool lift = (e.phase & (NSEventPhaseEnded | NSEventPhaseCancelled)) != 0;
    cui_input_scroll_phase(self.app->ui, e.momentumPhase != NSEventPhaseNone ? CUI_SCROLL_MOMENTUM
                                         : e.phase != NSEventPhaseNone ? CUI_SCROLL_FINGERS : CUI_SCROLL_WHEEL);
    cui_input_scroll(self.app->ui, dx, dy);
    if (lift) cui_input_scroll_phase(self.app->ui, e.phase & NSEventPhaseCancelled ? CUI_SCROLL_CANCELLED : CUI_SCROLL_MOMENTUM);
}

/* a pinch on the trackpad: the change since the last event, as a part of the size before it */
- (void)magnifyWithEvent:(NSEvent *)e { if (self.app) cui_input_pinch(self.app->ui, 1 + (float)e.magnification); }

/* AppKit asks for the cursor when the pointer comes in (and would show the arrow): the app's */
- (void)cursorUpdate:(NSEvent *)e {
    (void)e;
    if (!self.app) return;
    cui_cursor c = ((__bridge CUIPlat *)self.app->plat).cursor;
    [cui__mac_cursor(c < CUI_CURSOR_COUNT ? c : CUI_CURSOR_ARROW) set];
}

- (void)keyDown:(NSEvent *)e {
    if (!self.app) return;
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
    if (!self.app) return;
    if (self.app->key_hook && self.app->key_hook(self.app->key_hook_user, e.keyCode, false, cui__mac_mods(e.modifierFlags))) return;
    if (k) cui_input_key(self.app->ui, k, false, cui__mac_mods(e.modifierFlags));
}
- (void)flagsChanged:(NSEvent *)e {
    if (self.app && self.app->key_hook) {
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
    if (self.app) cui_input_key(self.app->ui, CUI_KEY_NONE, false, cui__mac_mods(e.modifierFlags));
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
    if (utf8 && self.app) cui_input_text(self.app->ui, utf8);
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

/** An empty application-defined event, posted to end a wait in nextEventMatchingMask:
 * that has no event of its own to return: a quit from the Dock or by Apple event, or
 * cui_app_wake from another thread (postEvent:atStart: may be called from any thread). */
static void cui__mac_wake(void) {
    NSEvent *wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
                                      timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0];
    [NSApp postEvent:wake atStart:NO];
}

/** Supply an autorelease pool on worker threads that do not use AppKit. */
void cui__plat_wake(cui_app *app) {
    (void)app;
    @autoreleasepool { cui__mac_wake(); }
}

@implementation CUIPlat
/** Let the app handle the close request while it still owns the window. */
- (BOOL)windowShouldClose:(NSWindow *)w { (void)w; cui__app_request_close(self.app); return NO; }
/* Quit from the menu, Cmd-Q, the Dock or AppleScript ends cui_app_run (or makes cui_app_frame
 * return false) the way closing the window does, so the code after it runs; an app that
 * intercepts close requests gets it as one. AppKit's default would call exit() from inside
 * the event loop. SDL2 and GLFW answer the same way. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender {
    (void)sender;
    self.app->quit_asked = true;
    cui__app_request_close(self.app);
    cui__mac_wake();
    return NSTerminateCancel;
}
/* The Dock icon clicked while the window is hidden (cui_app_hide): shown again */
- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender hasVisibleWindows:(BOOL)visible {
    (void)sender;
    if (!visible && !self.window.isVisible) [self.window makeKeyAndOrderFront:nil];
    return YES;
}
/* The system switched between light and dark, which is no event: end the wait for one, and
 * cui__plat_wait reads the new setting. */
- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context {
    (void)path; (void)object; (void)change; (void)context;
    if (self.app->desc.follow_system_theme) cui__mac_wake();
}
/* AppKit answers YES to isZoomed for every window that is not resizable. */
- (BOOL)zoomed { return !self.app->desc.fixed_size && self.window.isZoomed; }
- (void)noteNormal {
    if (self.animating || (self.window.styleMask & NSWindowStyleMaskFullScreen)) return;
    if (self.holdNormal) {
        if (self.zoomed) self.holdNormal = NO;
        return;
    }
    if (!self.zoomed && !self.window.isMiniaturized) self.normal = [self.window contentRectForFrameRect:self.window.frame];
}
- (BOOL)windowShouldZoom:(NSWindow *)w toFrame:(NSRect)frame {
    (void)frame;
    if (!w.isZoomed) {
        self.normal = [w contentRectForFrameRect:w.frame];
        self.holdNormal = YES;
    }
    return YES;
}
/* Centers the system's window buttons in the app's title bar, which is higher than the system's
 * (cui_app_desc.titlebar_height and titlebar_buttons_left, in the app's points: they grow with its zoom).
 * AppKit puts them back when it lays out the window, so CUIWindow calls this after that. In
 * fullscreen they are in a window of AppKit's own, over the menu bar. The placement in a bar of any
 * height follows Winc's TrafficLights (https://github.com/DEEIX-AI/Winc,
 * crates/winc-app/src/macos/window.rs, Apache-2.0). */
- (void)placeButtons {
    NSWindow *w = self.window;
    NSView *close = [w standardWindowButton:NSWindowCloseButton], *container = close.superview.superview;
    if (!self.app->plat || !self.app->title_bar || !container || close.window != w || cui__plat_is_fullscreen(self.app)) { [self buttonsEndAt:0]; return; }
    CGFloat bar = cui__app_title_bar_height(self.app), left = self.app->desc.titlebar_buttons_left * cui_zoom(self.app->ui);
    NSRect r = container.frame;
    r.origin.y = NSMaxY(r) - bar;
    r.size.height = bar;
    if (!NSEqualRects(r, container.frame)) container.frame = r;
    CGFloat x = left > 0 ? left : 13;   /* as far from the left edge as from the top */
    /* a bar the app paints keeps the step between them that this macOS has (20, or 23 since macOS 26) */
    NSView *second = [w standardWindowButton:NSWindowMiniaturizeButton];
    CGFloat step = self.app->desc.custom_titlebar ? second.frame.origin.x - close.frame.origin.x : 0;
    if (step < close.frame.size.width) step = close.frame.size.width + 6;
    CGFloat end = x;
    for (NSWindowButton k = NSWindowCloseButton; k <= NSWindowZoomButton; k++) {
        NSView *b = [w standardWindowButton:k];
        NSPoint at = NSMakePoint(x, round((bar - b.frame.size.height) / 2));
        if (!NSEqualPoints(b.frame.origin, at)) [b setFrameOrigin:at];
        end = x + b.frame.size.width;
        x += step;
    }
    [self buttonsEndAt:end];
}
- (void)buttonsEndAt:(CGFloat)end {
    if (end == self.buttonsEnd) return;
    self.buttonsEnd = end;
    cui_request_redraw(self.app->ui);
}
- (void)windowDidMove:(NSNotification *)n { (void)n; [self noteNormal]; }
- (void)windowWillMiniaturize:(NSNotification *)n { (void)n; self.wasZoomed = self.zoomed; }
- (void)windowDidResize:(NSNotification *)n {
    (void)n;
    [self noteNormal];
    [self placeButtons];
    if (self.gl) [self.gl update];
    cui_request_redraw(self.app->ui);
    if (self.window.inLiveResize) cui__app_live_frame(self.app);
}
/* The green button, the menu bar and Mission Control enter and leave fullscreen as well as
 * cui__plat_set_fullscreen, so the state follows these notifications. */
- (void)windowWillEnterFullScreen:(NSNotification *)n {
    (void)n;
    self.wasZoomed = self.zoomed;
    self.animating = YES;
    self.wantsFull = YES;
    [self placeButtons];   /* they go: the app's bar has their room */
}
- (void)windowWillExitFullScreen:(NSNotification *)n { (void)n; self.animating = YES; self.wantsFull = NO; }
- (void)windowDidEnterFullScreen:(NSNotification *)n { (void)n; [self fullscreenSettled]; }
- (void)windowDidExitFullScreen:(NSNotification *)n { (void)n; [self fullscreenSettled]; }
- (void)windowDidFailToEnterFullScreen:(NSWindow *)w { (void)w; [self fullscreenFailed]; }
- (void)windowDidFailToExitFullScreen:(NSWindow *)w { (void)w; [self fullscreenFailed]; }
- (BOOL)isFull { return (self.window.styleMask & NSWindowStyleMaskFullScreen) != 0; }
/* AppKit refuses while the display still shows another animation, such as a window that was closed on
 * its way out of fullscreen. Ask again for about five seconds, then stay as the window is. */
- (void)fullscreenFailed {
    if (self.failures++ >= 20) {
        self.wantsFull = self.isFull;
        [self fullscreenSettled];
        return;
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 4), dispatch_get_main_queue(), ^{
        if (!self.window) return;
        if (self.wantsFull == self.isFull) { [self fullscreenSettled]; return; }   /* asked to turn round meanwhile */
        self.animating = NO;   /* the notification sets it again, if AppKit starts */
        [self.window toggleFullScreen:nil];
    });
}
- (void)fullscreenSettled {
    self.animating = NO;
    self.failures = 0;
    BOOL full = self.isFull;
    [self placeButtons];
    if (!full && !self.wantsFull && self.app->desc.fixed_size) {   /* as cui__plat_set_fullscreen found it */
        self.window.styleMask &= ~NSWindowStyleMaskResizable;
        self.window.collectionBehavior &= ~NSWindowCollectionBehaviorFullScreenPrimary;
    }
    [self noteNormal];
    cui_request_redraw(self.app->ui);
    cui__mac_wake();
    if (full != self.wantsFull)   /* asked to turn round during the animation: once AppKit is done with it */
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self.window && !self.animating && self.wantsFull != self.isFull)
                [self.window toggleFullScreen:nil];
        });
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

/* Where the system's window buttons are over the app's title bar. */
static bool cui__mac_window_frame(void *user, cui_window_frame *frame) {
    cui_app *app = user;
    if (!cui__app_window_frame(app, frame)) return false;
    frame->system_buttons = true;
    if (cui__plat_is_fullscreen(app)) return true;   /* they come with the menu bar */
    CUIPlat *p = cui__p(app);
    [p placeButtons];
    NSRect all = NSZeroRect;
    for (NSWindowButton k = NSWindowCloseButton; k <= NSWindowZoomButton; k++) {
        NSView *b = [p.window standardWindowButton:k];
        if (b && b.window == p.window) all = NSUnionRect(all, [p.view convertRect:b.bounds fromView:b]);
    }
    float z = cui_zoom(app->ui);   /* the bar is laid out in the app's points */
    frame->system_buttons_rect = (cui_rect){ (float)all.origin.x / z, (float)all.origin.y / z, (float)all.size.width / z, (float)all.size.height / z };
    return true;
}

/* The content reaches under a title bar that shows only its buttons, or ends below it. */
static void cui__mac_caption_style(NSWindow *w, bool custom) {
    if (custom) w.styleMask |= NSWindowStyleMaskFullSizeContentView;
    else w.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
    w.titlebarAppearsTransparent = custom;
    w.titleVisibility = custom ? NSWindowTitleHidden : NSWindowTitleVisible;   /* the Window menu keeps the title */
}

static bool cui__mac_set_custom_title_bar(cui_app *app, bool custom) {
    if (custom == app->title_bar) return true;
    @autoreleasepool {
        CUIPlat *p = cui__p(app);
        if (p.animating) return false;
        NSSize size = p.view.bounds.size;
        NSRect outer = p.window.frame;
        app->title_bar = custom;
        /* what a zoomed or fullscreen window returns to keeps its outer size too */
        NSRect normal = [NSWindow frameRectForContentRect:p.normal styleMask:p.window.styleMask & ~NSWindowStyleMaskFullScreen];
        cui__mac_caption_style(p.window, custom);
        p.normal = [NSWindow contentRectForFrameRect:normal styleMask:p.window.styleMask & ~NSWindowStyleMaskFullScreen];
        if (!p.isFull) {   /* the window stays where it is; only the content's height changes */
            [p.window setFrame:outer display:NO];
            NSView *container = [p.window standardWindowButton:NSWindowCloseButton].superview.superview;
            if (!custom) [container.superview setNeedsLayout:YES];
        }
        [p placeButtons];
        [p noteNormal];
        if (p.gl) [p.gl update];
        if (!NSEqualSizes(size, p.view.bounds.size)) app->discard_frame = true;
    }
    return true;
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

static NSColor *cui__mac_background(cui_app *app) {
    cui_color bg = app->ui->theme.colors[CUI_TOKEN_BACKGROUND];
    return [NSColor colorWithSRGBRed:bg.r / 255.0 green:bg.g / 255.0 blue:bg.b / 255.0 alpha:1];
}

static NSVisualEffectMaterial cui__mac_material(cui_window_backdrop role) {
    if (role == CUI_BACKDROP_POPOVER) return NSVisualEffectMaterialPopover;
    if (@available(macOS 10.14, *)) {
        if (role == CUI_BACKDROP_WINDOW) return NSVisualEffectMaterialUnderWindowBackground;
        if (role != CUI_BACKDROP_SIDEBAR) return NSVisualEffectMaterialHUDWindow;   /* there is no plain blur: this one lets the most through */
    }
    return NSVisualEffectMaterialSidebar;
}

static cui_window_backdrop cui__mac_set_backdrop(cui_app *app, cui_window_backdrop role) {
    @autoreleasepool {
        CUIPlat *p = cui__p(app);
        NSWindow *w = p.window;
        if (app->gpu) return CUI_BACKDROP_NONE;   /* the Metal renderer draws opaque frames */
        if (p.gl) {
            GLint alpha = 0, opaque = role == CUI_BACKDROP_NONE;
            [p.gl.pixelFormat getValues:&alpha forAttribute:NSOpenGLPFAAlphaSize forVirtualScreen:p.gl.currentVirtualScreen];
            if (alpha < 8) return CUI_BACKDROP_NONE;
            [p.gl setValues:&opaque forParameter:NSOpenGLContextParameterSurfaceOpacity];
        }
        if (role == CUI_BACKDROP_NONE || role == CUI_BACKDROP_TRANSLUCENT) {
            [p.material removeFromSuperview];
            p.material = nil;
        } else {
            if (!p.material) {
                p.material = [[NSVisualEffectView alloc] initWithFrame:p.view.frame];
                p.material.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
                p.material.blendingMode = NSVisualEffectBlendingModeBehindWindow;
                [w.contentView addSubview:p.material positioned:NSWindowBelow relativeTo:p.view];
            }
            p.material.material = cui__mac_material(role);
            p.material.state = role == CUI_BACKDROP_BLUR_ALWAYS ? NSVisualEffectStateActive : NSVisualEffectStateFollowsWindowActiveState;
        }
        w.opaque = role == CUI_BACKDROP_NONE;
        w.backgroundColor = w.opaque ? cui__mac_background(app) : NSColor.clearColor;
        if (!w.opaque) w.ignoresMouseEvents = NO;   /* said explicitly, clear pixels take clicks too */
        /* AppKit shapes the shadow after what is opaque and keeps it when that moves: it would show
         * through a clear background. */
        w.hasShadow = role != CUI_BACKDROP_TRANSLUCENT;
    }
    return role;
}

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
        p.theme = cui_get_theme_mode(app->ui);
        p.background = app->ui->theme.colors[CUI_TOKEN_BACKGROUND];
        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
        if (!app->desc.fixed_size) style |= NSWindowStyleMaskResizable;
        NSRect frame = NSMakeRect(0, 0, app->desc.width, app->desc.height);
        NSWindow *w = [[CUIWindow alloc] initWithContentRect:frame styleMask:style backing:NSBackingStoreBuffered defer:NO];
        w.releasedWhenClosed = NO;
        app->title_bar = app->desc.custom_title_bar || app->desc.custom_titlebar;
        if (app->title_bar) {
            cui__mac_caption_style(w, true);
            [w setContentSize:frame.size];
        }
        w.title = [NSString stringWithUTF8String:app->title];
        w.contentMinSize = NSMakeSize(app->desc.min_width, app->desc.min_height);
        w.acceptsMouseMovedEvents = YES;
        w.delegate = p;
        if (!NSApp.delegate) NSApp.delegate = p;   /* an app that set its own delegate keeps it */
        w.backgroundColor = cui__mac_background(app);
        if (@available(macOS 10.14, *)) {
            w.appearance = [NSAppearance appearanceNamed:app->desc.theme == CUI_THEME_DARK ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        }
        const cui_window_placement *pl = app->desc.placement;
        BOOL placed = NO;
        if (pl && pl->has_position) {
            NSRect content = NSMakeRect(pl->x, cui__mac_main_top() - pl->y - app->desc.height, app->desc.width, app->desc.height);
            NSRect outer = [w frameRectForContentRect:content];
            CGFloat bar = app->title_bar ? cui__app_title_bar_height(app) : NSMaxY(outer) - NSMaxY(content);
            NSRect caption = NSMakeRect(outer.origin.x, NSMaxY(outer) - bar, outer.size.width, bar);
            for (NSScreen *screen in NSScreen.screens)
                if (NSIntersectsRect(screen.visibleFrame, caption)) placed = YES;
            if (placed) [w setFrame:outer display:NO];
        }
        if (!placed) [w center];
        CUIView *v = [[CUIView alloc] initWithFrame:frame];
        v.app = app;
        app->backdrop.apply = cui__mac_set_backdrop;
        v.wantsBestResolutionOpenGLSurface = YES;
        /* A backdrop's material is a view under the app's. The container is there from the start: a view
         * that moves to another parent loses the mouse button it holds. */
        NSView *container = [[NSView alloc] initWithFrame:frame];
        w.contentView = container;
        v.frame = container.bounds;
        v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [container addSubview:v];
        [v registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
        [w makeFirstResponder:v];
        p.window = w;
        p.view = v;
        p.normal = [w contentRectForFrameRect:w.frame];
        app->plat = (__bridge_retained void *)p;
        [p placeButtons];
        cui_platform_iface pi;
        memset(&pi, 0, sizeof pi);
        pi.user = app;
        pi.set_clipboard = cui__mac_set_clip;
        pi.get_clipboard = cui__mac_get_clip;
        pi.set_cursor = cui__mac_set_cursor;
        pi.set_text_input_rect = cui__mac_text_input_rect;
        pi.window_frame = cui__mac_window_frame;   /* no window_button: the system's own buttons act by themselves */
        app->set_custom_title_bar = cui__mac_set_custom_title_bar;
        cui_set_platform(app->ui, &pi);
        if (@available(macOS 10.14, *)) [NSApp addObserver:p forKeyPath:@"effectiveAppearance" options:0 context:NULL];
    }
    return true;
}

void cui__plat_show(cui_app *app) {
    CUIPlat *p = cui__p(app);
    [p.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    const cui_window_placement *pl = app->desc.placement;
    if (pl && pl->state == CUI_WINDOW_MAXIMIZED && !p.window.isZoomed) [p.window zoom:nil];
    if (app->desc.fullscreen) cui__plat_set_fullscreen(app, true);
}

void cui__plat_shutdown(cui_app *app) {
    if (!app->plat) return;
    CUIPlat *p = (__bridge_transfer CUIPlat *)app->plat;
    app->plat = NULL;
    if (p.gl) { [NSOpenGLContext clearCurrentContext]; p.gl = nil; }
    p.window.delegate = nil;
    if (NSApp.delegate == p) NSApp.delegate = nil;
    /* AppKit can still send the view a mouseExited: for the closed window, after `app` is freed */
    p.window.contentView = nil;
    if (p.view.tracking) [p.view removeTrackingArea:p.view.tracking];
    p.view.tracking = nil;
    p.view.app = NULL;
    if (@available(macOS 10.14, *)) [NSApp removeObserver:p forKeyPath:@"effectiveAppearance"];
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
        NSOpenGLPixelFormatAttribute soft[] = {   /* with alpha too: a backdrop needs it */
            NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersion3_2Core,
            NSOpenGLPFAColorSize, 24, NSOpenGLPFAAlphaSize, 8, NSOpenGLPFADoubleBuffer, 0
        };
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
void *cui__plat_native_display(cui_app *app) { (void)app; return NULL; }

/* The title bar, a backdrop's material, and what shows behind the picture while the window is
 * resized follow the app's theme: also when the app switches it with cui_set_theme, which is no
 * event, so the loop checks before each wait. The background fades over a few frames. */
static void cui__mac_sync_window_theme(cui_app *app) {
    CUIPlat *p = cui__p(app);
    cui_theme_mode mode = cui_get_theme_mode(app->ui);
    if (mode != p.theme) {
        p.theme = mode;
        if (@available(macOS 10.14, *))
            p.window.appearance = [NSAppearance appearanceNamed:mode == CUI_THEME_DARK ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    }
    cui_color bg = app->ui->theme.colors[CUI_TOKEN_BACKGROUND], old = p.background;
    if (memcmp(&bg, &old, sizeof bg) != 0) {
        p.background = bg;
        if (p.window.opaque) p.window.backgroundColor = cui__mac_background(app);
    }
}

/* title_bar: AppKit takes a double click anywhere in the titlebar's band as one on the title bar
 * and zooms the window, even over the app's own buttons there (two quick clicks on two of them do it).
 * The app decides what a double click in that band does (cui_app_titlebar_double_click on its empty
 * parts), so such a press, its drags and its release go to the view, not through the window. */
static BOOL cui__mac_titlebar_double(cui_app *app, NSEvent *e) {
    static BOOL held;   /* a press taken from AppKit: its drags and release follow it */
    CUIPlat *p = cui__p(app);
    if (!app->title_bar || cui__plat_is_fullscreen(app) || !p.view || e.window != p.window) return NO;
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
        cui__mac_sync_window_theme(app);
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

void cui__plat_restore(cui_app *app) {
    NSWindow *w = cui__p(app).window;
    if (w.isMiniaturized) [w deminiaturize:nil];
    else if (cui__p(app).zoomed) [w zoom:nil];
}

void cui__plat_set_fullscreen(cui_app *app, bool on) {
    CUIPlat *p = cui__p(app);
    if (p.animating) { p.wantsFull = on; return; }   /* fullscreenSettled goes there */
    if (on && app->desc.fixed_size) {   /* AppKit makes only a resizable window fullscreen; undone when it is back */
        p.window.styleMask |= NSWindowStyleMaskResizable;
        p.window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
    }
    p.wantsFull = on;
    [p.window toggleFullScreen:nil];
}

bool cui__plat_is_fullscreen(cui_app *app) {
    CUIPlat *p = cui__p(app);
    return p.animating ? p.wantsFull : p.isFull;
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
    return w.isMiniaturized ? CUI_WINDOW_MINIMIZED : cui__p(app).zoomed ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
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
    bool maximized = p.window.isMiniaturized || cui__plat_is_fullscreen(app) ? p.wasZoomed : p.zoomed;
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
