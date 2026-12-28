/* The system's part of a macOS window, its title bar and what shows behind the app's picture, follows
 * a theme that the app switches with cui_set_theme. */
#include <cui/cui_app.h>
#import <Cocoa/Cocoa.h>
#include <stdio.h>

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void frames(cui_app *app, int n) {
    while (n-- > 0 && cui_app_frame(app)) cui_text(cui_app_ui(app), "Theme");
}

/* Whether the window looks like the theme in use, once its colors have faded over. */
static bool matches(cui_app *app) {
    NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
    cui_color bg = cui_theme_get(cui_app_ui(app))->colors[CUI_TOKEN_BACKGROUND];
    NSColor *c = [w.backgroundColor colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
    bool dark = false;
    if (@available(macOS 10.14, *)) dark = [w.effectiveAppearance.name isEqualToString:NSAppearanceNameDarkAqua];
    return dark == (cui_get_theme_mode(cui_app_ui(app)) == CUI_THEME_DARK) && lround(c.redComponent * 255) == bg.r &&
           lround(c.greenComponent * 255) == bg.g && lround(c.blueComponent * 255) == bg.b;
}

static void run(cui_renderer_kind renderer) {
    cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Theme", .width = 300, .height = 200, .hidden = true,
                                                   .continuous = true, .no_vsync = true, .renderer = renderer });
    CHECK(app != NULL);
    if (!app) return;
    cui_set_reduced_motion(cui_app_ui(app), true);
    frames(app, 3);
    CHECK(matches(app));
    cui_set_theme(cui_app_ui(app), CUI_THEME_DARK);
    frames(app, 60);
    CHECK(cui_get_theme_mode(cui_app_ui(app)) == CUI_THEME_DARK && matches(app));
    cui_set_theme(cui_app_ui(app), CUI_THEME_LIGHT);
    frames(app, 60);
    CHECK(matches(app));
    /* what the app gives the window itself stays until the theme changes */
    NSWindow *w = (__bridge NSWindow *)cui_app_native_window(app);
    w.backgroundColor = NSColor.redColor;
    if (@available(macOS 10.14, *)) w.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    frames(app, 5);
    CHECK([w.backgroundColor isEqual:NSColor.redColor]);
    if (@available(macOS 10.14, *)) CHECK([w.appearance.name isEqualToString:NSAppearanceNameDarkAqua]);
    cui_app_destroy(app);
}

int main(void) {
    if (@available(macOS 10.14, *)) {} else return 77;
    @autoreleasepool {
        run(CUI_RENDERER_AUTO);
        run(CUI_RENDERER_SOFTWARE);
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed != 0;
}
