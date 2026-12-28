/* The macOS window of an app that draws its own title bar (cui_app_desc.custom_title_bar): the
 * content under the system's title bar, the place of the window buttons, what moves the window
 * and a double click. The window stays hidden: what would move, zoom or minimize it is counted
 * instead. */
#include <cui/cui.h>
#include <cui/cui_app.h>
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#include <stdio.h>
#include <string.h>

static int g_checks, g_failed, g_drags, g_zooms, g_minimizes;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

@interface NSWindow (CUITest)
- (void)cui_zoom:(id)s;
@end
@implementation NSWindow (CUITest)
- (void)cui_drag:(NSEvent *)e { (void)e; g_drags++; }
- (void)cui_zoom:(id)s { (void)s; g_zooms++; }
- (void)cui_minimize:(id)s { (void)s; g_minimizes++; }
@end
static void replace(SEL a, SEL b) {
    method_exchangeImplementations(class_getInstanceMethod([NSWindow class], a), class_getInstanceMethod([NSWindow class], b));
}

static struct { bool sidebar, rtl, own; int tools; cui_id tool, side_title, main_first; } g;

static void frame(cui_ctx *ui) {
    if (g.own) {   /* a bar the app paints: a control and the rest a drag area */
        cui_row(ui, .width = CUI_FILL, .height = CUI_PX(52)) {
            cui_box(ui, .width = CUI_PX(200)) {}
            if (cui_canvas(ui, "tool", CUI_PX(40), CUI_FILL, NULL, NULL, 0).clicked) g.tools++;
            cui_window_drag_area(ui, "drag", CUI_FILL, CUI_FILL);
        }
        return;
    }
    cui_row(ui, .width = CUI_FILL, .height = CUI_FILL, .direction = g.rtl ? CUI_DIRECTION_RTL : CUI_DIRECTION_INHERIT) {
        if (g.sidebar) cui_column(ui, .width = CUI_PX(200), .height = CUI_FILL) {
            cui_title_bar(ui, "side", .no_window_buttons = true) {
                cui_box(ui, .id = "first", .width = CUI_PX(10), .height = CUI_PX(10)) {}
                g.side_title = cui_make_id(ui, "first");
            }
        }
        cui_column(ui, .width = CUI_FILL, .height = CUI_FILL) {
            cui_title_bar(ui, "main") {
                cui_box(ui, .id = "first", .width = CUI_PX(10), .height = CUI_PX(10)) {}
                g.main_first = cui_make_id(ui, "first");
                cui_spacer(ui);
                if (cui_button(ui, "Tool", .size = CUI_SIZE_SM)) g.tools++;
                g.tool = cui_last_id(ui);
            }
        }
    }
}
static void frames(cui_app *app, int n) {
    while (n--) { cui_request_redraw(cui_app_ui(app)); if (!cui_app_frame(app)) return; frame(cui_app_ui(app)); }
}

/* the view CUI draws in: the content view, or the one above the others in it */
static NSView *view_of(NSWindow *w) {
    NSView *v = w.contentView;
    return v.subviews.count ? v.subviews.lastObject : v;
}
static NSRect button_rect(NSWindow *w, NSWindowButton k) {
    NSView *b = [w standardWindowButton:k];
    return [view_of(w) convertRect:b.bounds fromView:b];
}
static bool buttons_placed(NSWindow *w) {
    CGFloat x = 13;
    for (NSWindowButton k = NSWindowCloseButton; k <= NSWindowZoomButton; k++) {
        NSRect r = button_rect(w, k);
        if (r.origin.x != x || NSMidY(r) != 20) return false;
        x += r.size.width + 6;
    }
    return true;
}
/* where the first thing in a segment under the buttons starts: after them, a gap and the padding */
static float after_buttons(NSWindow *w) { return (float)NSMaxX(button_rect(w, NSWindowZoomButton)) + 6 + 8; }
/* the height of the system's title bar, which depends on the version of macOS */
static CGFloat system_bar(void) {
    return [NSWindow frameRectForContentRect:NSMakeRect(0, 0, 100, 100) styleMask:NSWindowStyleMaskTitled].size.height - 100;
}
static NSView *hit(NSWindow *w, float x, float y) {
    return [w.contentView.superview hitTest:NSMakePoint(x, w.frame.size.height - y)];
}
static NSEvent *mouse(NSWindow *w, NSEventType type, float x, float y, int clicks) {
    return [NSEvent mouseEventWithType:type location:[view_of(w) convertPoint:NSMakePoint(x, y) toView:nil] modifierFlags:0
                             timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:clicks pressure:1];
}
/* Events arrive between frames, so each step ends the open one first. */
static void click(cui_app *app, float x, float y, int clicks) {
    NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
    cui_end_frame(cui_app_ui(app));
    [view_of(w) mouseMoved:mouse(w, NSEventTypeMouseMoved, x, y, 0)];
    frames(app, 2);
    cui_end_frame(cui_app_ui(app));
    [view_of(w) mouseDown:mouse(w, NSEventTypeLeftMouseDown, x, y, clicks)];
    frames(app, 2);
    cui_end_frame(cui_app_ui(app));
    [view_of(w) mouseUp:mouse(w, NSEventTypeLeftMouseUp, x, y, clicks)];
    frames(app, 2);
}

static void test_custom(void) {
    printf("cocoa title bar: content, window buttons, drag and double click\n");
    memset(&g, 0, sizeof g);
    g.sidebar = true;
    cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Title bar test", .width = 640, .height = 400, .hidden = true, .custom_title_bar = true });
    CHECK(app != NULL);
    if (!app) return;
    cui_ctx *ui = cui_app_ui(app);
    NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
    CHECK(cui_app_custom_title_bar(app));
    frames(app, 1);
    /* the sidebar's segment leaves the place of the buttons free from the first frame on */
    frames(app, 1);
    CHECK(cui_get_rect(ui, g.side_title).x == after_buttons(w));
    CHECK(cui_get_rect(ui, g.main_first).x == 200 + 8);
    frames(app, 2);
    CHECK(cui_get_rect(ui, g.side_title).x == after_buttons(w));

    CHECK(view_of(w).frame.size.width == 640 && view_of(w).frame.size.height == 400);
    CHECK(w.frame.size.height == 400);
    CHECK(buttons_placed(w));
    CHECK([w.title isEqualToString:@"Title bar test"]);

    /* AppKit puts the buttons back at these */
    cui_app_set_title(app, "Another title");
    [w displayIfNeeded];
    [w layoutIfNeeded];
    CHECK(buttons_placed(w));
    cui_app_set_size(app, 700, 420);
    CHECK(view_of(w).frame.size.height == 420);
    [w displayIfNeeded];
    [w layoutIfNeeded];
    CHECK(buttons_placed(w));
    frames(app, 3);

    /* the pointer reaches the system's buttons there, and the content elsewhere */
    for (NSWindowButton k = NSWindowCloseButton; k <= NSWindowZoomButton; k++)
        CHECK([hit(w, (float)NSMidX(button_rect(w, k)), 20) isDescendantOf:[w standardWindowButton:k]]);
    CHECK(hit(w, 120, 20) == view_of(w) && hit(w, 300, 10) == view_of(w) && hit(w, 300, 38) == view_of(w));
    CHECK(!view_of(w).mouseDownCanMoveWindow);

    /* the bar's empty space moves the window, its controls do not */
    click(app, 300, 20, 1);
    CHECK(g_drags == 1);
    click(app, 120, 20, 1);
    CHECK(g_drags == 2);
    cui_rect tool = cui_get_rect(ui, g.tool);
    click(app, tool.x + tool.w / 2, tool.y + tool.h / 2, 1);
    CHECK(g_drags == 2 && g.tools == 1);
    click(app, 300, 200, 1);
    CHECK(g_drags == 2);

    /* a double click does what the user's settings say */
    static struct { const char *action; int zooms, minimizes; } said[] = { { "Maximize", 1, 0 }, { "Minimize", 0, 1 }, { "None", 0, 0 }, { "", 1, 0 } };
    for (int k = 0; k < 4; k++) {
        NSMutableDictionary *args = [NSMutableDictionary dictionary];
        args[@"AppleActionOnDoubleClick"] = @(said[k].action);
        [[NSUserDefaults standardUserDefaults] setVolatileDomain:args forName:NSArgumentDomain];
        g_zooms = g_minimizes = 0;
        click(app, 300, 20, 2);
        CHECK(g_zooms == said[k].zooms && g_minimizes == said[k].minimizes);
        click(app, tool.x + tool.w / 2, tool.y + tool.h / 2, 2);
        CHECK(g_zooms == said[k].zooms && g_minimizes == said[k].minimizes);
    }
    CHECK(g_drags == 2);

    /* without the sidebar the main segment is under the buttons, from its first frame there on */
    g.sidebar = false;
    frames(app, 2);
    CHECK(cui_get_rect(ui, g.main_first).x == after_buttons(w));
    frames(app, 2);
    CHECK(cui_get_rect(ui, g.main_first).x == after_buttons(w));
    g.sidebar = true;
    frames(app, 2);
    CHECK(cui_get_rect(ui, g.main_first).x == 200 + 8 && cui_get_rect(ui, g.side_title).x == after_buttons(w));

    /* the system's title bar and back, on the same window */
    NSRect outer = w.frame;
    CHECK(cui_app_set_custom_title_bar(app, false) && !cui_app_custom_title_bar(app));
    CHECK(NSEqualRects(w.frame, outer) && view_of(w).frame.size.height == 420 - system_bar());
    CHECK(NSMaxY(button_rect(w, NSWindowCloseButton)) <= 0 && !buttons_placed(w));   /* above the content again */
    CHECK(!w.titlebarAppearsTransparent && w.titleVisibility == NSWindowTitleVisible);
    frames(app, 3);
    CHECK(cui_get_rect(ui, g.side_title).x == 8);
    click(app, 300, 20, 1);
    CHECK(g_drags == 2);
    CHECK(cui_app_set_custom_title_bar(app, true) && cui_app_custom_title_bar(app));
    CHECK(NSEqualRects(w.frame, outer) && view_of(w).frame.size.height == 420 && buttons_placed(w));
    frames(app, 3);
    CHECK(cui_get_rect(ui, g.side_title).x == after_buttons(w));

    /* right to left the buttons stay on the left, where the main segment is then */
    g.rtl = true;
    frames(app, 4);
    cui_rect t = cui_get_rect(ui, g.tool);
    CHECK(t.x == after_buttons(w));
    CHECK(cui_get_rect(ui, g.side_title).x == 700 - 8 - 10);
    cui_app_destroy(app);
}

static void test_placement(void) {
    printf("cocoa title bar: placement and the system's title bar\n");
    memset(&g, 0, sizeof g);
    cui_window_placement at = { .x = 200, .y = 150, .width = 500, .height = 300, .has_position = true }, now;
    for (int custom = 0; custom < 2; custom++) {
        cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Placement", .placement = &at, .hidden = true, .custom_title_bar = custom });
        CHECK(app && cui_app_placement(app, &now));
        CHECK(now.x == at.x && now.y == at.y && now.width == at.width && now.height == at.height);
        NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
        CHECK(w.frame.size.height == (custom ? 300 : 300 + system_bar()));
        frames(app, 3);
        CHECK(cui_get_rect(cui_app_ui(app), g.main_first).x == (custom ? after_buttons(w) : 8));
        cui_app_destroy(app);
    }
    /* a maximized window returns to the same outer size after the title bar changed */
    for (int custom = 0; custom < 2; custom++) {
        cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Maximized", .placement = &at, .hidden = true, .custom_title_bar = custom });
        CHECK(app != NULL);
        NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
        [w cui_zoom:nil];   /* the system's own zoom: they are exchanged */
        CHECK(w.isZoomed && !w.isVisible);
        CHECK(cui_app_set_custom_title_bar(app, !custom) && cui_app_placement(app, &now));
        int bar = (int)system_bar(), more = custom ? -bar : bar;
        CHECK(now.x == at.x && now.width == at.width);
        CHECK(now.height == at.height + more && now.y == at.y - more);
        CHECK(cui_app_set_custom_title_bar(app, custom) && cui_app_placement(app, &now));
        CHECK(now.y == at.y && now.height == at.height);
        cui_app_destroy(app);
    }
    cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Fixed", .width = 400, .height = 300, .fixed_size = true, .hidden = true, .custom_title_bar = true });
    [[NSUserDefaults standardUserDefaults] setVolatileDomain:@{ @"AppleActionOnDoubleClick" : @"Maximize" } forName:NSArgumentDomain];
    frames(app, 3);
    g_zooms = 0;
    click(app, 200, 20, 2);
    CHECK(g_zooms == 0);   /* a fixed-size window does not zoom */
    cui_app_destroy(app);
}

static void test_own_bar(void) {
    printf("cocoa title bar: the app's own, its drag area and the window buttons\n");
    memset(&g, 0, sizeof g);
    g.own = true;
    NSWindow *plain = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 200, 100)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:YES];
    CGFloat step = [plain standardWindowButton:NSWindowMiniaturizeButton].frame.origin.x - [plain standardWindowButton:NSWindowCloseButton].frame.origin.x;
    cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Own bar", .width = 640, .height = 400, .hidden = true, .custom_titlebar = true,
                                                   .titlebar_height = 52, .titlebar_buttons_left = 20 });
    CHECK(app != NULL);
    if (!app) return;
    NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
    frames(app, 3);
    for (int k = 0; k < 3; k++) {
        NSRect r = button_rect(w, (NSWindowButton)k);
        CHECK(r.origin.x == 20 + k * step && fabs(NSMidY(r) - 26) <= 1);
    }
    CHECK(cui_app_titlebar_buttons_end(app) == (float)NSMaxX(button_rect(w, NSWindowZoomButton)));
    [[NSUserDefaults standardUserDefaults] setVolatileDomain:@{ @"AppleActionOnDoubleClick" : @"Maximize" } forName:NSArgumentDomain];
    g_drags = g_zooms = 0;
    click(app, 400, 45, 1);
    CHECK(g_drags == 1 && g_zooms == 0 && !cui_mouse_down(cui_app_ui(app), CUI_MOUSE_LEFT));
    click(app, 400, 45, 2);
    CHECK(g_drags == 1 && g_zooms == 1);
    click(app, 220, 26, 1);   /* the control */
    click(app, 400, 100, 1);   /* under the bar */
    CHECK(g_drags == 1 && g.tools == 1);
    cui_app_destroy(app);
}

int main(void) {
    @autoreleasepool {
        replace(@selector(performWindowDragWithEvent:), @selector(cui_drag:));
        replace(@selector(zoom:), @selector(cui_zoom:));
        replace(@selector(miniaturize:), @selector(cui_minimize:));
        test_custom();
        test_placement();
        test_own_bar();
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
