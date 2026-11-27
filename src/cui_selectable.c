/* Selectable text: a scope whose text (plain text and markdown) can be
 * selected with the pointer and copied.
 *
 * The scope is a box. Its paint callback runs after layout and before its
 * children are painted, so it collects the runs of laid-out text inside it,
 * draws the selection behind them and keeps the runs for the next frame's
 * input (recording what only layout knows, as docs/architecture.md allows).
 * A position is a run and a byte offset in it; runs are in document order. */
#include "cui_internal.h"

typedef struct {
    cui__text_run *runs;     /* last layout's runs; s points into text */
    int n, cap;
    char *text;
    size_t text_len, text_cap;
    int a_run, a_off, f_run, f_off;   /* anchor and focus */
    bool has, dragging;
    float dx, dy;            /* screen minus layout coordinates (scrolling) */
} cui__sel_state;

typedef struct { cui_id id; int first, last; cui_color color; } cui__sel_paint;

static void cui__sel_free(cui_ctx *ui, void *p) {
    cui__sel_state *st = p;
    cui__free(ui, st->runs);
    cui__free(ui, st->text);
}

/* ---- collecting runs ---- */

static void cui__sel_add(cui_ctx *ui, cui__sel_state *st, const cui__text_run *r) {
    CUI__GROW(ui, st->runs, st->n, st->cap, 1);
    if (st->text_len + (size_t)r->len + 1 > st->text_cap) {
        size_t c = st->text_cap ? st->text_cap * 2 : 4096;
        while (c < st->text_len + (size_t)r->len + 1) c *= 2;
        st->text = cui__realloc(ui, st->text, c);
        st->text_cap = c;
    }
    cui__text_run *d = &st->runs[st->n++];
    *d = *r;
    memcpy(st->text + st->text_len, r->s, (size_t)r->len);
    d->s = (const char *)(uintptr_t)st->text_len;   /* an offset until all runs are in */
    st->text_len += (size_t)r->len;
    st->text[st->text_len] = 0;
}

/* plain text: one run per line, placed as cui__paint_text_lines places it */
static void cui__sel_text_node(cui_ctx *ui, cui__sel_state *st, const cui_node *n, int index) {
    float lh = n->font_size * n->line_height;
    int align = n->text_align;
    if (align == CUI_TEXT_START) align = n->rtl ? CUI_TEXT_RIGHT : CUI_TEXT_LEFT;
    else if (align == CUI_TEXT_END) align = n->rtl ? CUI_TEXT_LEFT : CUI_TEXT_RIGHT;
    int k = 0;
    for (int start = 0, i = 0; i <= n->text_len; i++) {
        bool wrapped = (n->flags & CUI_NF_WRAP) && n->lines;
        if (wrapped) {
            if (k >= n->text_lines) break;
            start = n->lines[k].start;
            i = n->lines[k].end;
        } else if (i < n->text_len && n->text[i] != '\n') {
            continue;
        }
        float w = cui__text_width(ui, n->font, n->font_size, n->text + start, i - start, false);
        float x = n->rect.x;
        if (align == CUI_TEXT_CENTER) x += (n->rect.w - w) * 0.5f;
        else if (align == CUI_TEXT_RIGHT) x += n->rect.w - w;
        cui__text_run r = { { x, n->rect.y + lh * (float)k, w, lh }, n->text + start, i - start, n->font, n->font_size, 0, index };
        cui__sel_add(ui, st, &r);
        k++;
        if (wrapped) { if (k >= n->text_lines) break; i = n->lines[k].start - 1; }
        else start = i + 1;
    }
}

static void cui__sel_collect(cui_ctx *ui, cui__sel_state *st, int first, int last) {
    st->n = 0;
    st->text_len = 0;
    cui__text_run tmp[512];
    for (int i = first; i < last && i < ui->node_count; i++) {
        const cui_node *n = &ui->nodes[i];
        int m = cui__markdown_runs(ui, n, i, tmp, 512);
        if (!m) m = cui__code_runs(ui, n, i, tmp, 512);
        for (int k = 0; k < m; k++) cui__sel_add(ui, st, &tmp[k]);
        if (!m && (n->flags & CUI_NF_TEXT) && n->font != CUI_FONT_ICONS && n->text_len > 0) cui__sel_text_node(ui, st, n, i);
    }
    for (int i = 0; i < st->n; i++) st->runs[i].s = st->text + (uintptr_t)st->runs[i].s;
}

/* ---- positions ---- */

static float cui__sel_x(cui_ctx *ui, const cui__text_run *r, int off) {
    return r->r.x + r->pad_left + cui__text_width(ui, r->font, r->size, r->s, off, false);
}

/* the position nearest to a layout point: the closest line, then the closest run on it */
static bool cui__sel_hit(cui_ctx *ui, const cui__sel_state *st, float x, float y, int *run, int *off) {
    int best = -1;
    float bd = 1e30f;
    for (int i = 0; i < st->n; i++) {
        const cui_rect *r = &st->runs[i].r;
        float dy = y < r->y ? r->y - y : y > r->y + r->h ? y - (r->y + r->h) : 0;
        float dx = x < r->x ? r->x - x : x > r->x + r->w ? x - (r->x + r->w) : 0;
        float d = dy * 1000.0f + dx;
        if (d < bd) { bd = d; best = i; }
    }
    if (best < 0) return false;
    const cui__text_run *r = &st->runs[best];
    *run = best;
    *off = cui__text_hit(ui, r->font, r->size, r->s, r->len, x - r->r.x - r->pad_left);
    return true;
}

static void cui__sel_order(const cui__sel_state *st, int *r0, int *o0, int *r1, int *o1) {
    bool fwd = st->a_run < st->f_run || (st->a_run == st->f_run && st->a_off <= st->f_off);
    *r0 = fwd ? st->a_run : st->f_run; *o0 = fwd ? st->a_off : st->f_off;
    *r1 = fwd ? st->f_run : st->a_run; *o1 = fwd ? st->f_off : st->a_off;
}

static bool cui__sel_word_char(unsigned char c) { return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'); }

/* ---- the selected text ---- */

static char *cui__sel_text(cui_ctx *ui, const cui__sel_state *st) {
    if (!st->has || !st->n) return NULL;
    int r0, o0, r1, o1;
    cui__sel_order(st, &r0, &o0, &r1, &o1);
    if (r1 >= st->n) { r1 = st->n - 1; o1 = st->runs[r1].len; }
    size_t cap = 1;
    for (int i = r0; i <= r1; i++) cap += (size_t)st->runs[i].len + 1;
    char *out = cui__frame_alloc(ui, cap), *o = out;
    float row_top = 0, row_bottom = 0;   /* the band of the row the current node began on */
    for (int i = r0; i <= r1; i++) {
        const cui__text_run *r = &st->runs[i];
        if (i > r0) {   /* a new line, or a new block, between runs; a cell to the right on the same row, a tab */
            const cui__text_run *p = &st->runs[i - 1];
            if (r->node != p->node && r->r.x >= p->r.x + p->r.w - 0.5f && r->r.y < row_bottom - 0.5f && r->r.y + r->r.h > row_top + 0.5f) *o++ = '\t';
            else if (r->r.y >= p->r.y + p->r.h * 0.5f || r->node != p->node) *o++ = '\n';
        }
        if (i == r0 || r->node != st->runs[i - 1].node) {   /* the row a node starts: a table's next cell is beside it */
            if (i == r0 || r->r.y >= row_bottom - 0.5f) { row_top = r->r.y; row_bottom = r->r.y + r->r.h; }
            else if (r->r.y + r->r.h > row_bottom) row_bottom = r->r.y + r->r.h;
        }
        int s = i == r0 ? o0 : 0, e = i == r1 ? o1 : r->len;
        if (e > s) { memcpy(o, r->s + s, (size_t)(e - s)); o += e - s; }
    }
    *o = 0;
    return out;
}

static void cui__paint_selection(cui_ctx *ui, cui_node *n, void *data) {
    cui__sel_paint *p = data;
    cui__sel_state *st = cui_state(ui, p->id, sizeof *st);
    cui_rect screen = cui__xform_rect(ui, n->rect);
    st->dx = screen.x - n->rect.x;
    st->dy = screen.y - n->rect.y;
    cui__sel_collect(ui, st, p->first, p->last);
    if (!st->has || !st->n) return;
    int r0, o0, r1, o1;
    cui__sel_order(st, &r0, &o0, &r1, &o1);
    if (r1 >= st->n) { r1 = st->n - 1; o1 = st->runs[r1].len; }
    for (int i = r0; i <= r1; i++) {
        const cui__text_run *r = &st->runs[i];
        int s = i == r0 ? o0 : 0, e = i == r1 ? o1 : r->len;
        float x0 = cui__sel_x(ui, r, s), x1 = i == r1 ? cui__sel_x(ui, r, e) : r->r.x + r->r.w;
        if (r->own_paint && i != r1 && x1 - x0 < 4) x1 = x0 + 4;   /* an empty line of code inside the selection still shows */
        if (x1 <= x0) continue;
        cui_rect band = { x0, r->r.y, x1 - x0, r->r.h };
        if (r->own_paint) cui__code_select(ui, &ui->nodes[r->node], band, p->color);
        else cui_draw_rect(ui, band, CUI_CORNERS(2), p->color);
    }
}

/* ---- the scope ---- */

static void cui__sel_input(cui_ctx *ui, cui_id id, cui__sel_state *st, cui_interact r) {
    float lx = ui->mx - st->dx, ly = ui->my - st->dy;
    int run, off;
    if (r.hovered && st->n) cui__set_cursor(ui, CUI_CURSOR_TEXT);
    if (ui->mpressed[0]) {
        if (!r.hovered) { st->has = false; return; }   /* a click anywhere else clears it */
        if (!cui__sel_hit(ui, st, lx, ly, &run, &off)) return;
        const cui__text_run *t = &st->runs[run];
        if (ui->click_count >= 3) {           /* the paragraph */
            int a = run, b = run;
            while (a > 0 && st->runs[a - 1].node == t->node) a--;
            while (b + 1 < st->n && st->runs[b + 1].node == t->node) b++;
            st->a_run = a; st->a_off = 0; st->f_run = b; st->f_off = st->runs[b].len;
            st->has = true;
        } else if (ui->click_count == 2) {    /* the word */
            int s = off, e = off;
            while (s > 0 && cui__sel_word_char((unsigned char)t->s[s - 1])) s--;
            while (e < t->len && cui__sel_word_char((unsigned char)t->s[e])) e++;
            st->a_run = st->f_run = run; st->a_off = s; st->f_off = e;
            st->has = e > s;
        } else {
            st->a_run = st->f_run = run;
            st->a_off = st->f_off = off;
            st->has = false;
            st->dragging = true;
        }
    } else if (st->dragging && ui->mdown[0]) {
        if (cui__sel_hit(ui, st, lx, ly, &run, &off)) {
            st->f_run = run;
            st->f_off = off;
            st->has = st->a_run != st->f_run || st->a_off != st->f_off;
        }
    } else {
        st->dragging = false;
    }
    if (st->has && !cui_wants_keyboard(ui)) {
        if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_C)) {
            char *text = cui__sel_text(ui, st);
            if (text) cui_set_clipboard_text(ui, text);
        }
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) st->has = false;
    }
    (void)id;
}

void cui_selectable_begin(cui_ctx *ui, const char *id_str, const cui_selectable_opts *o) {
    cui_selectable_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui_interact r = cui__interact(ui, id, CUI_IF_DRAG);
    cui__sel_state *st = cui_state(ui, id, sizeof *st);
    cui_state_on_free(ui, id, cui__sel_free);
    cui__sel_input(ui, id, st, r);
    int i = cui__node_new(ui, id);
    cui_box b;
    memset(&b, 0, sizeof b);
    b.width = o->width.kind ? o->width : CUI_FILL;
    b.height = o->height;
    b.gap = o->gap;
    cui__apply_box(ui, &ui->nodes[i], &b);
    cui__mark_interactive(ui, i, CUI_IF_DRAG);
    cui__sel_paint *p = cui__frame_alloc(ui, sizeof *p);
    p->id = id;
    p->first = i + 1;
    p->color = ui->accent == CUI_ACCENT_NEUTRAL ? cui_alpha(cui_oklch(0.6f, 0.13f, 250, 1), 0.28f) : cui_alpha(CUI_C(ui, ACCENT), 0.26f);
    ui->nodes[i].paint = cui__paint_selection;
    ui->nodes[i].paint_data = p;
    cui__open(ui, i);
}

void cui_selectable_end(cui_ctx *ui) {
    int i = cui__current(ui);
    if (i >= 0 && ui->nodes[i].paint == cui__paint_selection) ((cui__sel_paint *)ui->nodes[i].paint_data)->last = ui->node_count;
    cui__close(ui);
}

const char *cui_selectable_text(cui_ctx *ui, const char *id_str) {
    cui__sel_state *st = cui_state(ui, cui_make_id(ui, id_str), sizeof *st);
    return cui__sel_text(ui, st);
}
