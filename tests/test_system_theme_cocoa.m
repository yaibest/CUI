/* An idle macOS window that follows the system's theme takes a change of it at once, without waiting
 * for an event. The appearance of the test itself stands in for the system's. */
#include <cui/cui_app.h>
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static cui_app *app;
static int frames, step, quiet, ticks;

static void set_system(cui_theme_mode mode) API_AVAILABLE(macos(10.14)) {
    NSApp.appearance = [NSAppearance appearanceNamed:mode == CUI_THEME_DARK ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
}

/* Runs every 50 ms from the main queue, inside the app's wait for events and without ending it.
 * Each step begins once the one before has had its effect, however long that takes. */
static void tick(void) API_AVAILABLE(macos(10.14)) {
    cui_ctx *ui = cui_app_ui(app);
    bool dark = cui_get_theme_mode(ui) == CUI_THEME_DARK, idle = !cui_needs_redraw(ui);
    if (step == 0) {          /* idle for a while: nothing but the change can wake the window */
        quiet = !dark && idle ? quiet + 1 : 0;
        if (quiet == 5) { set_system(CUI_THEME_DARK); step = 1; }
    } else if (step == 1) {   /* taken, and drawn with it */
        if (dark && idle && cui_theme_get(ui)->colors[CUI_TOKEN_BACKGROUND].r < 60) {
            cui_app_follow_system_theme(app, false);
            set_system(CUI_THEME_LIGHT);
            quiet = 0;
            step = 2;
        }
    } else if (++quiet == 10) {   /* no longer followed */
        CHECK(dark);
        step = 3;
    }
    if (step == 3 || ++ticks == 400) {
        cui_app_quit(app);
        cui_app_wake(app);
        return;
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 20), dispatch_get_main_queue(), ^{ tick(); });
}

int main(void) {
    if (@available(macOS 10.14, *)) {} else return 77;
    @autoreleasepool {
        /* a window that is gone no longer listens */
        cui_app_destroy(cui_app_create(&(cui_app_desc){ .title = "Gone", .hidden = true }));
        app = cui_app_create(&(cui_app_desc){ .title = "System theme", .width = 300, .height = 200, .hidden = true });
        CHECK(app != NULL);
        if (!app) return 1;
        if (@available(macOS 10.14, *)) {
            set_system(CUI_THEME_LIGHT);
            cui_app_follow_system_theme(app, true);
            tick();
        }
        while (cui_app_frame(app)) {
            frames++;
            cui_text(cui_app_ui(app), "Theme");
        }
        if (step != 3) printf("  stopped at step %d\n", step);
        CHECK(step == 3);
        CHECK(frames > 0 && frames < 200);
        cui_app_destroy(app);
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
