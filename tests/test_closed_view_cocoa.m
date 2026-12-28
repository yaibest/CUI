/* AppKit can send the view of a macOS window events that were under way when the app closed it,
 * such as a mouseExited: for a window under the pointer. By then the app is freed: with
 * MallocScribble=1, which ctest sets, a handler that still reads it crashes. */
#include <cui/cui_app.h>
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static NSEvent *mouse(NSEventType type) {
    return [NSEvent mouseEventWithType:type location:NSMakePoint(20, 20) modifierFlags:0 timestamp:0 windowNumber:0
                               context:nil eventNumber:0 clickCount:1 pressure:1];
}
static NSEvent *key(NSEventType type) {
    return [NSEvent keyEventWithType:type location:NSZeroPoint modifierFlags:0 timestamp:0 windowNumber:0 context:nil
                          characters:@"a" charactersIgnoringModifiers:@"a" isARepeat:NO keyCode:0];
}

static void send_all(NSView *v) {
    [v mouseMoved:mouse(NSEventTypeMouseMoved)];
    [v mouseDown:mouse(NSEventTypeLeftMouseDown)];
    [v mouseUp:mouse(NSEventTypeLeftMouseUp)];
    [v mouseExited:mouse(NSEventTypeMouseMoved)];   /* reads only that the pointer left */
    [v rightMouseDown:mouse(NSEventTypeRightMouseDown)];
    [v rightMouseUp:mouse(NSEventTypeRightMouseUp)];
    [v keyDown:key(NSEventTypeKeyDown)];
    [v keyUp:key(NSEventTypeKeyUp)];
    [(id<NSTextInputClient>)v insertText:@"a" replacementRange:NSMakeRange(NSNotFound, 0)];
    [(id<NSDraggingDestination>)v draggingExited:nil];
}

static void frames(cui_app *app, int n) {
    while (n-- > 0 && cui_app_frame(app)) cui_text(cui_app_ui(app), "Closing");
}

int main(void) {
    @autoreleasepool {
        cui_app_desc desc = { .title = "Closing", .width = 300, .height = 200, .hidden = true, .continuous = true };
        cui_app *app = cui_app_create(&desc);
        CHECK(app != NULL);
        if (!app) return 1;
        frames(app, 3);
        NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
        NSView *view = w.contentView.subviews.count ? w.contentView.subviews.lastObject : w.contentView;
        [view updateTrackingAreas];
        CHECK(view.trackingAreas.count > 0);
        cui_app_destroy(app);

        CHECK(view.window == nil);
        CHECK(view.trackingAreas.count == 0);
        send_all(view);
        app = cui_app_create(&desc);   /* the process goes on, with a window of another app */
        CHECK(app != NULL);
        if (!app) return 1;
        frames(app, 3);
        cui_end_frame(cui_app_ui(app));   /* events arrive between frames */
        send_all(view);
        cui_app_destroy(app);
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
