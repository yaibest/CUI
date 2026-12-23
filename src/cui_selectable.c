/* Selectable text: a scope whose text (plain text and markdown) can be
 * selected with the pointer and copied.
 *
 * The scope is a box. Its paint callback runs after layout and before its
 * children are painted, so it collects the runs of laid-out text inside it,
 * draws the selection behind them and keeps the runs for the next frame's
 * input (recording what only layout knows, as docs/architecture.md allows).
 * A position is a run and a byte offset in it; runs are in document order. */
#include "cui_internal.h"

#define CUI__SEL_EXT_IDS 64   /* components with their own lines whose press starts a selection; past this, a drag across them still selects */
#define CUI__SEL_BANDS 256    /* bands kept for one component's own paint; lines past this copy but show no band */

typedef struct {
    cui__text_run *runs;     /* last layout's runs; s points into text */
    int n, cap;
    char *text;
    size_t text_len, text_cap;
    int a_run, a_off, f_run, f_off;   /* anchor and focus */
    bool has, dragging;
    float dx, dy;            /* screen minus layout coordinates (scrolling) */
    cui_id ext_ids[CUI__SEL_EXT_IDS];   /* components with lines (cui_selectable_lines) at the last paint: a press on them is ours */
    int next_ids;
} cui__sel_state;

/* lines an app gave for one component (cui_selectable_lines), frame memory */
typedef struct { int node; cui_id id; cui_selectable_line *lines; int n; cui_font font; float size; } cui__sel_ext;

typedef struct cui__sel_paint {
    cui_id id; int first, last; cui_color color;
    struct cui__sel_paint *prev;        /* the scope around it while building */
    cui__sel_ext *ext; int next, ext_cap;
    bool app;                           /* the app's own selection (cui_selectable_opts.pointer) */
} cui__sel_paint;

/* a component's bands for its own paint (cui_selectable_bands), kept in its state for this frame */
typedef struct { uint64_t frame; int n; cui_color c; cui_rect b[CUI__SEL_BANDS]; } cui__sel_bands;
#define CUI__SEL_BANDS_SALT 0x5E1BA4D5u

/* a box with a background between a run and the scope (a table, a bubble): it draws the bands over
 * its background, under the text, in place of the scope (frame memory) */
typedef struct { cui__paint_fn orig; void *orig_data; cui_rect *b; int n, cap; cui_color c; } cui__sel_under;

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

static void cui__sel_collect(cui_ctx *ui, cui__sel_state *st, const cui__sel_paint *p) {
    st->n = 0;
    st->text_len = 0;
    st->next_ids = 0;
    if (p->app) {   /* the app selects: only whose press is ours */
        for (int e = 0; e < p->next && e < CUI__SEL_EXT_IDS; e++) st->ext_ids[st->next_ids++] = p->ext[e].id;
        return;
    }
    cui__text_run tmp[512];
    int e = 0;
    for (int i = p->first; i < p->last && i < ui->node_count; i++) {
        const cui_node *n = &ui->nodes[i];
        while (e < p->next && p->ext[e].node < i) e++;
        if (e < p->next && p->ext[e].node == i) {   /* an app's own lines */
            const cui__sel_ext *x = &p->ext[e];
            if (st->next_ids < CUI__SEL_EXT_IDS) st->ext_ids[st->next_ids++] = x->id;
            for (int k = 0; k < x->n; k++) {
                const cui_selectable_line *l = &x->lines[k];
                cui__text_run r = { { n->rect.x + l->x, n->rect.y + l->y, l->w, l->h }, l->text, l->len, x->font, x->size, 0, i, true, e + 1 };
                cui__sel_add(ui, st, &r);
            }
            continue;
        }
        int m = cui__markdown_runs(ui, n, i, tmp, 512);
        if (!m) m = cui__code_runs(ui, n, i, tmp, 512);
        for (int k = 0; k < m; k++) { tmp[k].ext = 0; cui__sel_add(ui, st, &tmp[k]); }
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

static void cui__paint_under(cui_ctx *ui, cui_node *n, void *data) {
    cui__sel_under *u = data;
    if (u->orig) u->orig(ui, n, u->orig_data);
    for (int k = 0; k < u->n; k++) cui_draw_rect(ui, u->b[k], CUI_CORNERS(2), u->c);
}

/* the innermost box with a background between node and the scope, which paints over the scope's
 * bands; the node itself when its text is drawn after its background (a text node) */
static int cui__sel_cover(cui_ctx *ui, int node, int scope) {
    int i = ui->nodes[node].paint ? ui->nodes[node].parent : node;   /* a node that paints its text itself would cover a band it drew */
    for (; i >= 0 && i != scope; i = ui->nodes[i].parent)
        if (ui->nodes[i].bg.a) return i;
    return -1;
}

/* draw a band where it shows: by the scope, by the box that covers it, or by the app's component */
static void cui__sel_band_out(cui_ctx *ui, const cui__sel_paint *p, int scope, const cui__text_run *r, cui_rect band, int *cover_of, int *cover) {
    if (r->ext) {
        const cui__sel_ext *x = &p->ext[r->ext - 1];
        cui__sel_bands *b = cui_state(ui, x->id ^ CUI__SEL_BANDS_SALT, sizeof *b);
        if (b->frame != ui->frame) { b->frame = ui->frame; b->n = 0; }
        if (b->n < CUI__SEL_BANDS) b->b[b->n++] = band;
        b->c = p->color;
        return;
    }
    cui__sel_behind(ui, scope, r->node, r->own_paint, band, p->color, cover_of, cover);
}

void cui__sel_behind(cui_ctx *ui, int scope, int node, bool own_paint, cui_rect band, cui_color color, int *cover_of, int *cover) {
    if (own_paint) { cui__code_select(ui, &ui->nodes[node], band, color); return; }
    if (*cover_of != node) { *cover_of = node; *cover = cui__sel_cover(ui, node, scope); }
    cui_node *c = *cover >= 0 ? &ui->nodes[*cover] : NULL;
    if (c && c->paint != cui__paint_under) {
        if (c->paint && (c->flags & CUI_NF_PAINT_AFTER)) c = NULL;   /* one paint slot, taken after the children: drawn by the scope */
        else {
            cui__sel_under *u = cui__frame_alloc(ui, sizeof *u);
            memset(u, 0, sizeof *u);
            u->orig = c->paint;
            u->orig_data = c->paint_data;
            u->c = color;
            c->paint = cui__paint_under;
            c->paint_data = u;
        }
    }
    if (!c) { cui_draw_rect(ui, band, CUI_CORNERS(2), color); return; }
    cui__sel_under *u = c->paint_data;
    if (u->n == u->cap) {
        int cap = u->cap ? u->cap * 2 : 8;
        cui_rect *nb = cui__frame_alloc(ui, sizeof *nb * (size_t)cap);
        if (u->n) memcpy(nb, u->b, sizeof *nb * (size_t)u->n);
        u->b = nb;
        u->cap = cap;
    }
    u->b[u->n++] = band;
}

static void cui__paint_selection(cui_ctx *ui, cui_node *n, void *data) {
    cui__sel_paint *p = data;
    cui__sel_state *st = cui_state(ui, p->id, sizeof *st);
    cui_rect screen = cui__xform_rect(ui, n->rect);
    st->dx = screen.x - n->rect.x;
    st->dy = screen.y - n->rect.y;
    cui__sel_collect(ui, st, p);
    if (!st->has || !st->n) return;
    int r0, o0, r1, o1;
    cui__sel_order(st, &r0, &o0, &r1, &o1);
    if (r1 >= st->n) { r1 = st->n - 1; o1 = st->runs[r1].len; }
    int scope = (int)(n - ui->nodes), cover_of = -1, cover = -1;
    for (int i = r0; i <= r1; i++) {
        const cui__text_run *r = &st->runs[i];
        int s = i == r0 ? o0 : 0, e = i == r1 ? o1 : r->len;
        float x0 = cui__sel_x(ui, r, s), x1 = i == r1 ? cui__sel_x(ui, r, e) : r->r.x + r->r.w;
        if (r->own_paint && i != r1 && x1 - x0 < 4) x1 = x0 + 4;   /* an empty line of code inside the selection still shows */
        if (x1 <= x0) continue;
        cui_rect band = { x0, r->r.y, x1 - x0, r->r.h };
        cui__sel_band_out(ui, p, scope, r, band, &cover_of, &cover);
    }
}

/* ---- the scope ---- */

static void cui__sel_input(cui_ctx *ui, cui_id id, cui__sel_state *st, cui_interact r) {
    float lx = ui->mx - st->dx, ly = ui->my - st->dy;
    int run, off;
    if (r.hovered && st->n) cui__set_cursor(ui, CUI_CURSOR_TEXT);
    bool on_ext = false;   /* a component with its own lines (cui_selectable_lines) under the pointer */
    for (int k = 0; k < st->next_ids && !on_ext; k++) on_ext = ui->hot && ui->hot == st->ext_ids[k];
    if (on_ext) { r.hovered = true; if (st->n) cui__set_cursor(ui, CUI_CURSOR_TEXT); }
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

/* the app selects (cui_selectable_opts.pointer): what the pointer does over the text */
static void cui__sel_pointer(cui_ctx *ui, cui__sel_state *st, cui_interact r, cui_text_pointer *out) {
    memset(out, 0, sizeof *out);
    bool over = r.hovered;
    for (int k = 0; k < st->next_ids && !over; k++) over = ui->hot && ui->hot == st->ext_ids[k];
    out->over = over;
    out->at = (cui_vec2){ ui->mx, ui->my };
    out->pressed = over && ui->mpressed[0];
    out->right = over && ui->mpressed[1];
    out->clicks = ui->click_count;
    if (out->pressed) st->dragging = true;
    else if (!ui->mdown[0]) st->dragging = false;
    out->held = st->dragging;
    out->focused = r.focused;
    st->has = false;
    if (over || st->dragging) cui__set_cursor(ui, CUI_CURSOR_TEXT);
}

void cui_selectable_begin(cui_ctx *ui, const char *id_str, const cui_selectable_opts *o) {
    cui_selectable_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    int flags = CUI_IF_DRAG | (o->pointer ? CUI_IF_FOCUSABLE | CUI_IF_COMPONENT_INPUT | CUI_IF_TEXT : 0);
    cui_interact r = cui__interact(ui, id, flags);
    cui__sel_state *st = cui_state(ui, id, sizeof *st);
    cui_state_on_free(ui, id, cui__sel_free);
    if (o->pointer) cui__sel_pointer(ui, st, r, o->pointer);
    else cui__sel_input(ui, id, st, r);
    int i = cui__node_new(ui, id);
    cui_box b;
    memset(&b, 0, sizeof b);
    b.width = o->width.kind ? o->width : CUI_FILL;
    b.height = o->height;
    b.gap = o->gap;
    cui__apply_box(ui, &ui->nodes[i], &b);
    cui__mark_interactive(ui, i, flags);
    cui__sel_paint *p = cui__frame_alloc(ui, sizeof *p);
    memset(p, 0, sizeof *p);
    p->id = id;
    p->first = i + 1;
    p->app = o->pointer != NULL;
    p->color = ui->accent == CUI_ACCENT_NEUTRAL ? cui_alpha(cui_oklch(0.6f, 0.13f, 250, 1), 0.28f) : cui_alpha(CUI_C(ui, ACCENT), 0.26f);
    ui->nodes[i].paint = cui__paint_selection;
    ui->nodes[i].paint_data = p;
    p->prev = ui->building.selectable;
    ui->building.selectable = p;
    cui__open(ui, i);
}

void cui_selectable_end(cui_ctx *ui) {
    int i = cui__current(ui);
    if (i >= 0 && ui->nodes[i].paint == cui__paint_selection) {
        cui__sel_paint *p = ui->nodes[i].paint_data;
        p->last = ui->node_count;
        if (ui->building.selectable == p) ui->building.selectable = p->prev;
        if (p->app) ui->last_id = p->id;   /* a context menu after it is the text's */
    }
    cui__close(ui);
}

void cui_selectable_lines(cui_ctx *ui, const cui_selectable_line *lines, int count, cui_font font, float size) {
    cui__sel_paint *p = ui->building.selectable;
    if (!p || count <= 0 || ui->node_count <= p->first) return;
    if (p->next == p->ext_cap) {
        int cap = p->ext_cap ? p->ext_cap * 2 : 8;
        cui__sel_ext *nx = cui__frame_alloc(ui, sizeof *nx * (size_t)cap);
        if (p->next) memcpy(nx, p->ext, sizeof *nx * (size_t)p->next);
        p->ext = nx;
        p->ext_cap = cap;
    }
    cui__sel_ext *x = &p->ext[p->next++];
    x->node = ui->node_count - 1;   /* the component just built */
    x->id = ui->last_id;
    x->font = font;
    x->size = size;
    x->n = count;
    x->lines = cui__frame_alloc(ui, sizeof *x->lines * (size_t)count);
    for (int k = 0; k < count; k++) {
        x->lines[k] = lines[k];
        int len = lines[k].len > 0 ? lines[k].len : 0;
        char *t = cui__frame_alloc(ui, (size_t)len + 1);
        if (len) memcpy(t, lines[k].text, (size_t)len);
        t[len] = 0;
        x->lines[k].text = t;
        x->lines[k].len = len;
    }
}

int cui_selectable_bands(cui_ctx *ui, cui_id id, cui_rect *out, int cap, cui_color *color) {
    cui__sel_bands *b = cui__state_lazy(ui, id ^ CUI__SEL_BANDS_SALT, sizeof *b, false);   /* none made for a component never selected */
    if (!b || b->frame != ui->frame) return 0;
    int n = b->n < cap ? b->n : cap;
    memcpy(out, b->b, sizeof *out * (size_t)n);
    if (color) *color = b->c;
    return n;
}

const char *cui_selectable_text(cui_ctx *ui, const char *id_str) {
    cui__sel_state *st = cui_state(ui, cui_make_id(ui, id_str), sizeof *st);
    return cui__sel_text(ui, st);
}

/* a run's selected band (layout coordinates), as the paint draws it */
static cui_rect cui__sel_band(cui_ctx *ui, const cui__sel_state *st, int i, int r0, int o0, int r1, int o1) {
    const cui__text_run *r = &st->runs[i];
    int s = i == r0 ? o0 : 0, e = i == r1 ? o1 : r->len;
    float x0 = cui__sel_x(ui, r, s), x1 = i == r1 ? cui__sel_x(ui, r, e) : r->r.x + r->r.w;
    if (x1 < x0) x1 = x0;
    cui_rect b = { x0 + st->dx, r->r.y + st->dy, x1 - x0, r->r.h };
    return b;
}

bool cui_selectable_where(cui_ctx *ui, const char *id_str, cui_selection_where *out) {
    cui__sel_state *st = cui_state(ui, cui_make_id(ui, id_str), sizeof *st);
    if (!st->has || !st->n) return false;
    int r0, o0, r1, o1;
    cui__sel_order(st, &r0, &o0, &r1, &o1);
    if (r1 >= st->n) { r1 = st->n - 1; o1 = st->runs[r1].len; }
    if (r0 >= st->n) return false;
    out->first = cui__sel_band(ui, st, r0, r0, o0, r1, o1);
    out->last = cui__sel_band(ui, st, r1, r0, o0, r1, o1);
    out->dragging = st->dragging;
    return true;
}
