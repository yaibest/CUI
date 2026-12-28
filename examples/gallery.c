/* The CUI component gallery app. */
#include <cui/cui_app.h>
#include "gallery_more.h"
#include "gallery_ui.h"

static void frame(cui_ctx *ui, void *user) {
    static bool following;
    gallery_frame(ui, user);
    if (gallery_system_theme != following) cui_app_follow_system_theme(NULL, following = gallery_system_theme);
}

int main(void) {
    static gallery g;
    gallery_init(&g);
    return cui_app_run(&(cui_app_desc){ .title = "CUI Gallery", .width = 1240, .height = 820, .min_width = 720, .min_height = 480 }, frame, &g);
}
