/* Interface between the shared app loop and a windowing backend. */
#ifndef CUI_PLATFORM_H
#define CUI_PLATFORM_H

#include "../cui_internal.h"
#include "cui/cui_app.h"
#include "cui/cui_render.h"

struct cui_app {
    cui_ctx *ui;
    cui_app_desc desc;
    char title[256];
    cui_gl_renderer *gl;
    cui_sw_renderer *sw;
    struct cui_gpu_renderer *gpu;       /* the platform's GPU renderer (CUI_D3D12, CUI_VULKAN or CUI_METAL builds) */
    uint8_t *sw_pixels;
    int sw_w, sw_h;
    bool software;
    bool running;
    bool quit_asked;          /* the application was asked to quit (macOS: Cmd-Q, its menu, the Dock), not its window closed */
    bool in_frame;
    bool presented_once;
    bool force_present;       /* software: the window needs the whole picture again (exposed, resized) */
    double last_time;
    double last_present;
    double hz, hz_checked;     /* display refresh rate (60 when the backend cannot tell) and when it was asked */
    double pace_start;         /* vsync check: start of the current run of animation frames */
    int pace_frames, pace_fast;
    bool vsync_off;            /* vsync was asked for, but the swap does not wait: pace by the clock */
    bool present_fast;         /* the backend presents without vsync for a window transition: pace by the clock */
    bool low_latency;          /* cui_app_set_low_latency: no vsync, paced by the clock */
    bool woken;                /* another thread's wake (macOS: an application-defined event, Windows: WM_NULL) came
                                * since the frame began: with low_latency it starts the next frame early */
    bool (*key_hook)(void *user, int code, bool down, int mods);   /* cui_app_set_key_hook */
    void *key_hook_user;
    void (*frame_cb)(cui_ctx *ui, void *user);
    void *frame_user;
    bool in_live_resize;
    void *plat;                /* backend state */
    char *clipboard;           /* last clipboard string handed to CUI */
    const char *screenshot_path;  /* CUI_SCREENSHOT: save a PNG and quit */
    int screenshot_frames;
    int frames;
    cui_window_placement placement;   /* the copy desc.placement points to, when one was given */
};

/* Implemented by each backend. */
bool cui__plat_init(cui_app *app);
void cui__plat_shutdown(cui_app *app);
bool cui__plat_gl_create(cui_app *app, bool vsync);
void *cui__plat_gl_proc(const char *name);
void cui__plat_gl_swap(cui_app *app);
double cui__plat_refresh_hz(cui_app *app);   /* refresh rate of the window's display, 0 when unknown */
void cui__plat_gl_release(cui_app *app);   /* drop the GL context: the window goes on with software pictures */
void cui__plat_present(cui_app *app, const void *bgra, int w, int h, int stride);
/* software: shows only the part (x, y, pw, ph) of the buffer that changed; false when the
 * backend cannot, and the whole buffer is shown instead */
bool cui__plat_present_part(cui_app *app, const void *bgra, int w, int h, int stride, int x, int y, int pw, int ph);
void cui__plat_wait(cui_app *app, double timeout);   /* < 0 waits for the next event */
void cui__plat_metrics(cui_app *app, float *w, float *h, float *scale, int *fb_w, int *fb_h);
void cui__plat_set_title(cui_app *app, const char *title);
void cui__plat_set_size(cui_app *app, int w, int h);
void cui__plat_show(cui_app *app);
void *cui__plat_native(cui_app *app);
const char *cui__plat_name(void);
double cui__plat_now(void);
int cui__plat_system_dark(void);                      /* -1 unknown, 0 light, 1 dark */
bool cui__plat_file_dialog(cui_app *app, const cui_file_dialog_opts *o, char *out, size_t cap);
bool cui__plat_open_url(const char *url);
unsigned char *cui__plat_clipboard_image_raw(cui_app *app, size_t max_bytes, size_t *len, int *format);   /* NULL none */
unsigned char *cui__plat_image_png(int format, const unsigned char *data, size_t n, size_t max_bytes, size_t *len);   /* TIFF, DIB: any thread */
char *cui__plat_clipboard_files(cui_app *app);                                           /* "path\n"..., NULL none */
char *cui__plat_clipboard_html(cui_app *app, size_t max_bytes);                          /* UTF-8, NULL none */
unsigned char *cui__png_encode(const void *rgba, int w, int h, int stride, size_t *len);  /* cui_render_sw.c */

/* Shared helpers for backends. */
void cui__app_render(cui_app *app);                   /* end frame (if open), render, present */
void cui__app_live_frame(cui_app *app);               /* run one frame from inside a resize loop */
void cui__app_set_clipboard_cache(cui_app *app, const char *utf8);

void cui__plat_maximize(cui_app *app);
void cui__plat_drag_window(cui_app *app);           /* custom_titlebar: move the window with the pressed mouse */
void cui__plat_titlebar_double_click(cui_app *app);
float cui__plat_titlebar_buttons_end(cui_app *app); /* 0 when the window buttons are not over the content; window points, no zoom */
void cui__plat_zoom_changed(cui_app *app);         /* cui_app_set_zoom: the minimum size (desc times the zoom) and the window buttons again */
void cui__plat_minimize(cui_app *app);
void cui__plat_toggle_fullscreen(cui_app *app);
bool cui__plat_is_fullscreen(cui_app *app);
void cui__plat_restore(cui_app *app);
void cui__plat_hide(cui_app *app);                 /* off the screen and the taskbar (cui__plat_activate shows it) */
void cui__plat_activate(cui_app *app);             /* brought to the front, unminimized, given the keyboard */
cui_window_state cui__plat_window_state(cui_app *app);
void cui__plat_set_position(cui_app *app, int x, int y);
/* Fills in the normal size and place, and the state: maximized also for a minimized window that
 * comes back maximized. desc.placement, when set, has already set desc.width and desc.height;
 * cui__plat_init places the window and cui__plat_show opens it maximized. */
void cui__plat_placement(cui_app *app, cui_window_placement *out);

#endif
