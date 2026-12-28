/* Window backdrops on macOS: the material under the content, the window around it, the alpha of
 * the frame, and what must stay as it is when an app switches at any moment. The windows stay
 * hidden, and the fullscreen animation is only announced. */
#include <cui/cui.h>
#include <cui/cui_app.h>
#import <Cocoa/Cocoa.h>
#include <stdio.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wunguarded-availability-new"   /* main skips it all before macOS 10.14 */

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static void frames(cui_app *app, int n) {
    while (n--) { cui_request_redraw(cui_app_ui(app)); if (!cui_app_frame(app)) return; }
}
static cui_app *open_window(cui_renderer_kind renderer, cui_window_backdrop backdrop) {
    cui_app *app = cui_app_create_with_backdrop(&(cui_app_desc){ .title = "Backdrop test", .width = 400, .height = 300, .hidden = true, .no_vsync = true, .renderer = renderer }, backdrop, 64);
    CHECK(app != NULL);
    if (app) frames(app, 2);
    return app;
}
static NSWindow *window_of(cui_app *app) { return (__bridge NSWindow *)cui_app_native_window(app); }

static NSVisualEffectView *material(NSWindow *w) {
    NSVisualEffectView *found = nil;
    for (NSView *v in w.contentView.subviews)
        if ([v isKindOfClass:[NSVisualEffectView class]]) { CHECK(!found); found = (NSVisualEffectView *)v; }
    return found;
}
/* the view CUI draws in, which is above the material */
static NSView *content(NSWindow *w) { return w.contentView.subviews.lastObject; }

/* the alpha of the empty window's background */
static int background_alpha(cui_app *app) {
    const cui_draw_data *dd = cui_get_draw_data(cui_app_ui(app));
    int w = dd->width_px, h = dd->height_px;
    uint8_t *rgba = calloc((size_t)w * (size_t)h, 4);
    int alpha = rgba && cui_app_screenshot(app, rgba, w, h) ? rgba[((size_t)(h / 2) * (size_t)w + (size_t)(w / 2)) * 4 + 3] : -1;
    free(rgba);
    return alpha;
}
static bool fills(NSWindow *w) {
    for (NSView *v in w.contentView.subviews) if (!NSEqualRects(v.frame, w.contentView.bounds)) return false;
    return true;
}
static bool dark(NSWindow *w) { return [w.appearance.name isEqualToString:NSAppearanceNameDarkAqua]; }

static void test_roles(cui_renderer_kind renderer) {
    static const struct { cui_window_backdrop role; NSVisualEffectMaterial material; } roles[] = {
        { CUI_BACKDROP_WINDOW, NSVisualEffectMaterialUnderWindowBackground },
        { CUI_BACKDROP_SIDEBAR, NSVisualEffectMaterialSidebar },
        { CUI_BACKDROP_POPOVER, NSVisualEffectMaterialPopover },
        { CUI_BACKDROP_BLUR, NSVisualEffectMaterialHUDWindow },
        { CUI_BACKDROP_BLUR_ALWAYS, NSVisualEffectMaterialHUDWindow },
    };
    cui_app *app = open_window(renderer, CUI_BACKDROP_NONE);
    if (!app) return;
    NSWindow *w = window_of(app);
    NSView *view = content(w);
    CHECK(cui_app_backdrop(app) == CUI_BACKDROP_NONE);
    CHECK(w.opaque && w.hasShadow && !material(w));
    CHECK(background_alpha(app) == 255);
    for (size_t k = 0; k < sizeof roles / sizeof roles[0]; k++) {
        CHECK(cui_app_set_backdrop(app, roles[k].role));
        CHECK(cui_app_backdrop(app) == roles[k].role);
        frames(app, 2);
        NSVisualEffectView *m = material(w);
        CHECK(m && m.material == roles[k].material);
        CHECK(m && m.blendingMode == NSVisualEffectBlendingModeBehindWindow);
        CHECK(m && m.state == (roles[k].role == CUI_BACKDROP_BLUR_ALWAYS ? NSVisualEffectStateActive : NSVisualEffectStateFollowsWindowActiveState));
        CHECK(content(w) == view);
        CHECK(!w.opaque && w.hasShadow && w.backgroundColor.alphaComponent == 0);
        CHECK(background_alpha(app) == 0);
    }
    /* no shadow: it would stay where the content used to be */
    CHECK(cui_app_set_backdrop(app, CUI_BACKDROP_TRANSLUCENT));
    frames(app, 2);
    CHECK(!w.opaque && !w.hasShadow && !material(w));
    CHECK(background_alpha(app) == 64);
    cui_app_set_backdrop_opacity(app, 200);
    frames(app, 2);
    CHECK(background_alpha(app) == 200);

    CHECK(cui_app_set_backdrop(app, CUI_BACKDROP_NONE));
    frames(app, 2);
    CHECK(w.opaque && w.hasShadow && !material(w) && w.backgroundColor.alphaComponent == 1);
    CHECK(background_alpha(app) == 255);
    CHECK(!cui_app_set_backdrop(app, (cui_window_backdrop)99));
    CHECK(cui_app_backdrop(app) == CUI_BACKDROP_NONE);
    cui_app_destroy(app);
}

/* The view keeps its parent, and with it the mouse button it holds, the keyboard focus and what
 * can be dropped on it, whenever the app asks for a material. */
static void test_switching(cui_renderer_kind renderer) {
    cui_app *app = open_window(renderer, CUI_BACKDROP_NONE);
    if (!app) return;
    NSWindow *w = window_of(app);
    NSView *view = content(w), *parent = view.superview;
    CHECK(w.firstResponder == view);
    [(id<NSWindowDelegate>)w.delegate windowWillEnterFullScreen:[NSNotification notificationWithName:NSWindowWillEnterFullScreenNotification object:w]];
    CHECK(cui_app_set_backdrop(app, CUI_BACKDROP_SIDEBAR));
    [(id<NSWindowDelegate>)w.delegate windowWillExitFullScreen:[NSNotification notificationWithName:NSWindowWillExitFullScreenNotification object:w]];
    [(id<NSWindowDelegate>)w.delegate windowDidExitFullScreen:[NSNotification notificationWithName:NSWindowDidExitFullScreenNotification object:w]];
    frames(app, 2);
    CHECK(cui_app_backdrop(app) == CUI_BACKDROP_SIDEBAR);
    CHECK(view.superview == parent && w.contentView == parent);
    CHECK(w.firstResponder == view);
    CHECK([view.registeredDraggedTypes containsObject:NSPasteboardTypeFileURL]);

    cui_app_set_size(app, 520, 410);
    frames(app, 2);
    CHECK(fills(w));
    CHECK(cui_app_size(app).x == 520 && cui_app_size(app).y == 410);

    /* also when nothing else in the window changes */
    cui_set_theme(cui_app_ui(app), CUI_THEME_DARK);
    frames(app, 2);
    CHECK(dark(w));
    cui_set_theme(cui_app_ui(app), CUI_THEME_LIGHT);
    frames(app, 2);
    CHECK(!dark(w));
    cui_app_destroy(app);
}

static void test_startup(cui_renderer_kind renderer) {
    cui_app *app = open_window(renderer, CUI_BACKDROP_POPOVER);
    if (!app) return;
    CHECK(cui_app_backdrop(app) == CUI_BACKDROP_POPOVER);
    CHECK(material(window_of(app)) && fills(window_of(app)));
    cui_app_destroy(app);
}

int main(void) {
    static const cui_renderer_kind renderers[] = { CUI_RENDERER_SOFTWARE, CUI_RENDERER_OPENGL };
    @autoreleasepool {
        if (@available(macOS 10.14, *)) {
            for (int k = 0; k < 2; k++) {
                printf("cocoa backdrop: %s\n", k ? "OpenGL, where there is one" : "software");
                test_roles(renderers[k]);
                test_switching(renderers[k]);
                test_startup(renderers[k]);
            }
        }
    }
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
