/* cui_paint_rtl: a canvas's paint callback learns the direction the canvas was laid out in (its own box's, or one
 * around it), and nothing outside a paint callback. */
#include <cui/cui.h>
#include <cui/cui_render.h>
#include <stdio.h>
#include <stdlib.h>

static int seen[4], calls;
static void paint(cui_ctx *ui, cui_rect r, void *user) {
    (void)r;
    int k = *(const int *)user;
    seen[k] = cui_paint_rtl(ui) ? 1 : 2;
    calls++;
}

int main(void) {
    cui_sw_renderer *sw = cui_sw_create();
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(sw) });
    cui_set_viewport(ui, 200, 100, 1);
    int fails = 0;
    cui_begin_frame(ui, 1.0f / 60.0f);
    cui_column(ui, .width = CUI_FILL) {
        int a = 0, b = 1, c = 2, d = 3;
        cui_canvas(ui, "ltr", CUI_PX(20), CUI_PX(10), paint, &a, sizeof a);
        cui_row(ui, .direction = CUI_DIRECTION_RTL) {
            cui_canvas(ui, "rtl", CUI_PX(20), CUI_PX(10), paint, &b, sizeof b);
            cui_row(ui, .direction = CUI_DIRECTION_LTR) { cui_canvas(ui, "back", CUI_PX(20), CUI_PX(10), paint, &c, sizeof c); }
            cui_canvas(ui, "rtl-after", CUI_PX(20), CUI_PX(10), paint, &d, sizeof d);   /* (restored after the nested one) */
        }
    }
    if (cui_paint_rtl(ui)) { fails++; printf("FAIL: true while building\n"); }
    cui_end_frame(ui);
    if (cui_paint_rtl(ui)) { fails++; printf("FAIL: true after painting\n"); }
    static const int want[4] = { 2, 1, 2, 1 };
    for (int k = 0; k < 4; k++) if (seen[k] != want[k]) { fails++; printf("FAIL: canvas %d saw %d, want %d\n", k, seen[k], want[k]); }
    if (calls != 4) { fails++; printf("FAIL: %d paint calls\n", calls); }
    cui_destroy(ui);
    cui_sw_destroy(sw);
    printf("%s: cui_paint_rtl\n", fails ? "FAIL" : "ok");
    return fails ? 1 : 0;
}
