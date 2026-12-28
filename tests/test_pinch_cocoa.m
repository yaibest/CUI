/* The macOS window passes a pinch on the trackpad on: a magnify event, as the system builds it, sent
 * to a hidden window. */
#include <cui/cui.h>
#include <cui/cui_app.h>
#import <Cocoa/Cocoa.h>
#include <math.h>
#include <stdio.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* the fields a gesture event carries: its subtype (8: magnify) and the change of the size */
static NSEvent *magnify(double by) {
    CGEventRef e = CGEventCreate(NULL);
    CGEventSetType(e, (CGEventType)29);
    CGEventSetIntegerValueField(e, (CGEventField)110, 8);
    CGEventSetDoubleValueField(e, (CGEventField)113, by);
    NSEvent *event = [NSEvent eventWithCGEvent:e];
    CFRelease(e);
    return event;
}

/* from the event loop, between two frames, where the system's events come */
static void pinch(NSWindow *w, NSEvent *e) {
    NSView *view = w.contentView.subviews.lastObject;   /* the one CUI draws in */
    [view performSelector:@selector(magnifyWithEvent:) withObject:e afterDelay:0];
}

static cui_node_view view = { 0, 0, 1 };
static void frames(cui_app *app, int n) {
    while (n--) {
        cui_request_redraw(cui_app_ui(app));
        if (!cui_app_frame(app)) return;
        cui_input_mouse_move(cui_app_ui(app), 200, 150);
        if (cui_board_begin(cui_app_ui(app), "map", &view, .height = CUI_FILL)) cui_board_end(cui_app_ui(app));
    }
}

int main(void) {
    @autoreleasepool {
        cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Pinch", .width = 400, .height = 300, .hidden = true });
        CHECK(app != NULL);
        if (!app) return 1;
        NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
        frames(app, 4);
        NSEvent *in = magnify(0.25), *out = magnify(-0.5);
        CHECK(in.type == NSEventTypeMagnify && fabs(in.magnification - 0.25) < 1e-6);
        pinch(w, in);
        frames(app, 2);
        CHECK(fabsf(view.zoom - 1.25f) < 1e-4f);
        /* two in one frame multiply, and shrink as the system counts */
        pinch(w, in);
        pinch(w, out);
        frames(app, 2);
        CHECK(fabsf(view.zoom - 1.25f * 1.25f * 0.5f) < 1e-4f);
        CHECK(!w.isVisible);
        cui_app_destroy(app);
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
