/* What a backend without its own part for it answers: no title bar of the app's, no pictures, files or
 * HTML on the clipboard. Included once, by the backend's source file. */
#ifndef CUI_PLAT_NONE_H
#define CUI_PLAT_NONE_H

#include "cui_platform.h"

void cui__plat_drag_window(cui_app *app) { (void)app; }
void cui__plat_titlebar_double_click(cui_app *app) { (void)app; }
float cui__plat_titlebar_buttons_end(cui_app *app) { (void)app; return 0; }

unsigned char *cui__plat_clipboard_image_raw(cui_app *app, size_t max_bytes, size_t *len, int *format) {
    (void)app; (void)max_bytes;
    *len = 0;
    *format = CUI_CLIP_NONE;
    return NULL;
}
unsigned char *cui__plat_image_png(int format, const unsigned char *data, size_t n, size_t max_bytes, size_t *len) {
    (void)format; (void)data; (void)n; (void)max_bytes;
    *len = 0;
    return NULL;
}
char *cui__plat_clipboard_files(cui_app *app) { (void)app; return NULL; }
char *cui__plat_clipboard_html(cui_app *app, size_t max_bytes) { (void)app; (void)max_bytes; return NULL; }

#endif
