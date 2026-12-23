/* The Markdown view with a caret and a selection in its text (cui_markdown_opts.edit): the app edits the source, the
 * view stays laid out. Here: where each piece that was laid out came from in the source, kept from the latest layout, and
 * the questions asked of it (a point's offset, an offset's place, a row up or down). The rest of the view is
 * cui_markdown.c; what the two share is cui_markdown.h.
 *
 * While a view is built, text shown from a copy (md_copy) notes where the copy's parts are in the source, and nodes that
 * stand for source with no words of their own (a rule, a picture) are noted as parts (md_part). The root's paint runs
 * after layout and before its children: it goes through the nodes in order, writes the pieces down with their places and
 * draws the selection behind them; a last child of no size draws the caret over them. */
#include "cui_markdown.h"

#define MD_EDIT_SALT 0xED17A8E5u
#define MD_EDIT_CODE_LINES 256   /* a code block's lines asked for at a time */

/* a piece of the latest layout: the source's bytes [b, e), where they were drawn, and the characters drawn for them */
typedef struct {
    cui_rect r;            /* layout coordinates */
    int b, e;
    int text, len;         /* in the state's text */
    int eol;               /* the end of the source line that e is on */
    int node;
    cui_font font;
    float size, pad;
    bool unit, code;       /* one thing: a caret stands only at its ends; a code block's line (tabs, its own paint) */
} md_piece;

typedef struct { cui_md_block_info i; int edge, cell; } md_placed;   /* a table or code block laid out: its rows' tops and bottoms, its columns' lefts and rights (rows * 2 + cols * 2 from edge), its cells (rows * cols from cell) */

typedef struct {
    md_piece *p; int n, cap;
    md_placed *b; int bn, bcap;
    float *edge; int en, ecap;
    int *cell; int cn, ccap;
    char *text; int tn, tcap;
    int comp_at, comp_len;   /* the composition among the offsets kept (md_piece's count it in) */
    float dx, dy;            /* screen minus layout coordinates */
    uint64_t frame;          /* painted last: an older layout is not answered from */
} md_edit_state;

typedef struct { cui_id id; md_ctx *c; cui_md_edit e; int last; void (*paint)(cui_ctx *, cui_node *, void *); void *data; cui_color sel; } md_edit_paint;

/* ---- while building: where shown text came from ---- */

static void *md_grow(cui_ctx *ui, void *old, int n, int *cap, size_t size) {   /* frame memory, doubled */
    if (n < *cap) return old;
    int nc = *cap ? *cap * 2 : 16;
    void *p = cui__frame_alloc(ui, size * (size_t)nc);
    if (n) memcpy(p, old, size * (size_t)n);
    *cap = nc;
    return p;
}

/* a copy of the text is about to be shown: room for where up to `parts` parts of it came from (cui__md_copied: how many) */
md_from *cui__md_copy(md_ctx *c, const char *p, int len, int parts) {
    md_edit_ctx *d = &c->ed;
    d->copy = md_grow(c->ui, d->copy, d->ncopy, &d->copy_cap, sizeof *d->copy);
    md_copy *k = &d->copy[d->ncopy++];
    *k = (md_copy){ p, len, cui__frame_alloc(c->ui, sizeof(md_from) * (size_t)(parts + 1)), 0 };
    return k->f;
}
void cui__md_copied(md_ctx *c, int parts) { c->ed.copy[c->ed.ncopy - 1].n = parts; }

static int md_copy_part(const md_copy *k, int at) {   /* the part that byte `at` of the copy is in */
    int lo = 0, hi = k->n;
    while (hi - lo > 1) { int mid = (lo + hi) / 2; if (k->f[mid].at <= at) lo = mid; else hi = mid; }
    return lo;
}

static const md_copy *md_copy_of(md_ctx *c, const char *p) {   /* the copy p points into; NULL none */
    md_edit_ctx *d = &c->ed;
    for (int q = 0; q < 2; q++) {   /* mostly the last one asked for, or the one after it */
        int k = d->last + q;
        if (k < d->ncopy && p >= d->copy[k].p && p <= d->copy[k].p + d->copy[k].len) { d->last = k; return &d->copy[k]; }
    }
    for (int k = d->ncopy - 1; k >= 0; k--)
        if (p >= d->copy[k].p && p <= d->copy[k].p + d->copy[k].len) { d->last = k; return &d->copy[k]; }
    return NULL;
}

static bool md_in_src(const md_ctx *c, const char *p) { return p >= c->src && p <= c->src + c->len; }

/* the byte of the text shown at p, and the byte after the len shown from there; 0 for text that is not from it */
int cui__md_src(md_ctx *c, const char *p) {
    if (md_in_src(c, p)) return (int)(p - c->src);
    const md_copy *k = md_copy_of(c, p);
    if (!k || !k->n) return 0;
    const md_from *f = &k->f[md_copy_part(k, (int)(p - k->p))];
    return f->end >= 0 ? f->src : f->src + (int)(p - k->p) - f->at;
}
int cui__md_src_end(md_ctx *c, const char *p, int len) {
    if (len <= 0 || md_in_src(c, p)) return cui__md_src(c, p) + len;
    const md_copy *k = md_copy_of(c, p);
    if (!k || !k->n) return 0;
    int at = (int)(p - k->p) + len;
    const md_from *f = &k->f[md_copy_part(k, at - 1)];
    return f->end >= 0 ? f->end : f->src + at - f->at;
}

/* where in s[0, n] the caret whose element shows its marks is; -1 not in it */
int cui__md_reveal_in(md_ctx *c, const char *s, int n) {
    int rv = c->ed.reveal;
    if (rv < 0) return -1;
    if (md_in_src(c, s)) { int at = rv - (int)(s - c->src); return at >= 0 && at <= n ? at : -1; }
    const md_copy *k = md_copy_of(c, s);
    int unit = -1;
    for (int q = 0; k && q < k->n; q++) {
        const md_from *f = &k->f[q];
        int to = q + 1 < k->n ? k->f[q + 1].at : k->len;
        if (f->end >= 0) { if (rv > f->src && rv < f->end) unit = f->at; }
        else if (rv >= f->src && rv <= f->src + to - f->at) return f->at + rv - f->src;
    }
    return unit;
}

bool cui__md_on(const md_ctx *c, int b, int e) { return c->ed.reveal >= b && c->ed.reveal <= e && c->ed.reveal >= 0; }
/* the same for the source line L is the rest of (a quote's ">" and a list's indent before it included) */
bool cui__md_on_line(const md_ctx *c, md_line L) {
    int rv = c->ed.reveal;
    if (rv < 0 || rv > L.off + L.len) return false;
    if (rv >= L.off) return true;
    return !memchr(c->src + rv, '\n', (size_t)(L.off - rv));
}

int cui__md_part(md_ctx *c, int b, int e, int copy, bool weak) {
    md_edit_ctx *d = &c->ed;
    d->part = md_grow(c->ui, d->part, d->npart, &d->part_cap, sizeof *d->part);
    d->part[d->npart] = (md_part){ c->ui->node_count, c->ui->node_count, b, e, copy, weak };
    return d->npart++;
}
void cui__md_part_end(md_ctx *c, int part) { c->ed.part[part].node1 = c->ui->node_count; }

md_block *cui__md_block_begin(md_ctx *c, cui_md_block_kind kind, int b, int e) {
    md_edit_ctx *d = &c->ed;
    d->block = md_grow(c->ui, d->block, d->nblock, &d->block_cap, sizeof *d->block);
    md_block *k = &d->block[d->nblock++];
    memset(k, 0, sizeof *k);
    k->kind = kind; k->b = b; k->e = e;
    k->node0 = k->node1 = c->ui->node_count;
    return k;
}

/* a line with nothing on it but, maybe, spaces: a row of its height for the caret */
void cui__md_empty_line(md_ctx *c, md_line L, float lh) {
    cui_ctx *ui = c->ui;
    md_font f = cui__md_body(c);
    f.lh = lh;
    md_paint *p = cui__frame_alloc(ui, sizeof *p);
    md_seg *s = cui__frame_alloc(ui, sizeof *s);
    memset(p, 0, sizeof *p);
    memset(s, 0, sizeof *s);
    s->p = L.s; s->len = L.len; s->link = -1;
    s->w = L.len ? cui__text_width(ui, f.reg, f.size, L.s, L.len, false) : 0;
    p->seg = s; p->n = 1; p->f = f;
    p->fg = c->fg; p->mark_c = c->ed.mark_c;
    cui__md_inline_emit(c, NULL, &f, c->fg, 0, 0);
    ui->nodes[ui->node_count - 1].h = CUI_PX(lh);
    ui->nodes[ui->node_count - 1].paint_data = p;
}

/* a line of the source as it was written, in the code font and dimmed: a fence, a rule, a definition */
void cui__md_raw_line(md_ctx *c, md_line L, float W) {
    L = md_trim(L);
    md_font f = cui__md_body(c);
    f.reg = f.bold = f.mono;
    f.size = f.mono_size;
    md_run *r = cui__frame_alloc(c->ui, sizeof *r);
    memset(r, 0, sizeof *r);
    r->p = L.s; r->len = L.len; r->style = MS_MARK; r->link = -1;
    md_inline in = { r, L.len > 0, NULL, 0 };
    cui__md_inline_emit(c, &in, &f, c->ed.mark_c, 0, W);
}

/* ---- the pieces of the latest layout ---- */

static void md_edit_free(cui_ctx *ui, void *p) {
    md_edit_state *st = p;
    cui__free(ui, st->p);
    cui__free(ui, st->b);
    cui__free(ui, st->edge);
    cui__free(ui, st->cell);
    cui__free(ui, st->text);
}

static md_piece *md_piece_add(cui_ctx *ui, md_edit_state *st, const char *s, int len) {
    CUI__GROW(ui, st->p, st->n, st->cap, 1);
    CUI__GROW(ui, st->text, st->tn, st->tcap, len + 1);
    md_piece *q = &st->p[st->n++];
    memset(q, 0, sizeof *q);
    if (len) memcpy(st->text + st->tn, s, (size_t)len);
    q->text = st->tn;
    q->len = len;
    st->tn += len;
    return q;
}

static float md_edit_width(cui_ctx *ui, cui_font font, float size, bool code, const char *s, int len) {
    return code ? cui__code_line_w(ui, size, s, len) : cui__text_width(ui, font, size, s, len, false);
}

/* words drawn at r (one line's box): a piece, or one for each part of the copy they are in */
static void md_piece_words(md_ctx *c, md_edit_state *st, int node, cui_rect r, const char *s, int len, cui_font font, float size, float pad, bool code, int u0, int u1) {
    cui_ctx *ui = c->ui;
    if (u1 || md_in_src(c, s)) {
        md_piece *q = md_piece_add(ui, st, s, len);
        q->r = r; q->node = node; q->font = font; q->size = size; q->pad = pad; q->code = code;
        q->unit = u1 != 0;
        q->b = u1 ? u0 : (int)(s - c->src);
        q->e = u1 ? u1 : q->b + len;
        return;
    }
    const md_copy *k = md_copy_of(c, s);
    if (!k || !k->n) return;   /* not from the text */
    int at = (int)(s - k->p), end = at + len, first = md_copy_part(k, at);
    while (!len && first > 0 && k->f[first - 1].at == at) first--;   /* an empty line: its own place, not its break */
    for (int f = first; f < k->n; f++) {
        int from = CUI_MAX(at, k->f[f].at), to = f + 1 < k->n ? CUI_MIN(end, k->f[f + 1].at) : end;
        if (from > to || (from == to && len)) { if (from >= end) break; continue; }
        float x0 = from == at ? 0 : pad + md_edit_width(ui, font, size, code, s, from - at);
        float x1 = to == end ? r.w : pad + md_edit_width(ui, font, size, code, s, to - at);
        md_piece *q = md_piece_add(ui, st, k->p + from, to - from);
        q->r = (cui_rect){ r.x + x0, r.y, x1 - x0, r.h };
        q->node = node; q->font = font; q->size = size; q->code = code;
        q->pad = from == at ? pad : 0;
        q->unit = k->f[f].end >= 0;
        q->b = q->unit ? k->f[f].src : k->f[f].src + from - k->f[f].at;
        q->e = q->unit ? k->f[f].end : q->b + to - from;
        if (to >= end) break;
    }
}

static void md_collect_code(md_ctx *c, md_edit_state *st, int node, const md_copy *k) {
    cui_ctx *ui = c->ui;
    cui__text_run *run = cui__frame_alloc(ui, sizeof *run * MD_EDIT_CODE_LINES);
    const char *base = NULL;
    for (int skip = 0;; skip += MD_EDIT_CODE_LINES) {
        int m = cui__code_runs_from(ui, &ui->nodes[node], node, skip, run, MD_EDIT_CODE_LINES);
        if (m && !base) base = run[0].s;
        for (int q = 0; q < m; q++) md_piece_words(c, st, node, run[q].r, k->p + (run[q].s - base), run[q].len, run[q].font, run[q].size, 0, true, 0, 0);
        if (m < MD_EDIT_CODE_LINES) return;
    }
}

/* the box around the nodes [a, b) that are beside each other */
static cui_rect md_nodes_box(cui_ctx *ui, int a, int b) {
    cui_rect r = ui->nodes[a].rect;
    int parent = ui->nodes[a].parent;
    for (int i = a + 1; i < b; i++) {
        if (ui->nodes[i].parent != parent) continue;
        cui_rect q = ui->nodes[i].rect;
        float x1 = CUI_MAX(r.x + r.w, q.x + q.w), y1 = CUI_MAX(r.y + r.h, q.y + q.h);
        r.x = CUI_MIN(r.x, q.x); r.y = CUI_MIN(r.y, q.y);
        r.w = x1 - r.x; r.h = y1 - r.y;
    }
    return r;
}

/* spaces typed at a line's end are not laid out; under the caret they are a piece of their own, so it moves with them */
static void md_collect_tail(md_ctx *c, md_edit_state *st, int caret) {
    int from = caret, to = caret, best = -1;
    while (from > 0 && c->src[from - 1] == ' ') from--;
    while (to < c->len && c->src[to] == ' ') to++;
    if (from == caret || (to < c->len && c->src[to] != '\n' && c->src[to] != '\r' && c->src[to] != '|')) return;
    for (int k = 0; k < st->n; k++) {
        if (st->p[k].b <= caret && caret <= st->p[k].e && !(st->p[k].unit && st->p[k].e > caret)) return;   /* laid out */
        if (st->p[k].e == from) best = k;
    }
    if (best < 0) return;
    md_piece was = st->p[best];
    md_piece *q = md_piece_add(c->ui, st, c->src + from, caret - from);
    md_piece add = was;
    add.text = q->text; add.len = caret - from;
    add.b = from; add.e = caret;
    add.pad = 0; add.unit = false;
    add.r.x = was.r.x + was.r.w;
    add.r.w = md_edit_width(c->ui, was.font, was.size, was.code, c->src + from, caret - from);
    memmove(&st->p[best + 2], &st->p[best + 1], sizeof *st->p * (size_t)(st->n - best - 2));
    st->p[best + 1] = add;
}

static void md_blocks_collect(cui_ctx *ui, md_edit_state *st, const md_edit_ctx *d) {
    st->bn = st->en = st->cn = 0;
    for (int k = 0; k < d->nblock; k++) {
        const md_block *s = &d->block[k];
        if (s->node1 <= s->node0) continue;
        CUI__GROW(ui, st->b, st->bn, st->bcap, 1);
        md_placed *q = &st->b[st->bn++];
        memset(q, 0, sizeof *q);
        q->i.kind = s->kind; q->i.from = s->b; q->i.to = s->e;
        q->i.r = md_nodes_box(ui, s->node0, s->node1);
        q->i.shown_open = s->open;
        q->i.rows = s->rows; q->i.cols = s->cols;
        q->edge = st->en; q->cell = st->cn;
        int edges = (s->rows + s->cols) * 2, cells = s->rows * s->cols;
        if (!cells) continue;
        CUI__GROW(ui, st->edge, st->en, st->ecap, edges);
        CUI__GROW(ui, st->cell, st->cn, st->ccap, cells);
        for (int r = 0; r < s->rows; r++) { cui_rect n = ui->nodes[s->row[r]].rect; st->edge[st->en++] = n.y; st->edge[st->en++] = n.y + n.h; }
        for (int c = 0; c < s->cols; c++) { cui_rect n = ui->nodes[s->col[c]].rect; st->edge[st->en++] = n.x; st->edge[st->en++] = n.x + n.w; }
        memcpy(st->cell + st->cn, s->cell, sizeof(int) * (size_t)cells);
        st->cn += cells;
    }
}

static void md_edit_collect(cui_ctx *ui, md_edit_state *st, const md_edit_paint *ep, int root) {
    md_ctx *c = ep->c;
    st->n = st->tn = 0;
    st->comp_at = c->ed.comp_at;
    st->comp_len = c->ed.comp_len;
    int part = 0, weak = -1, weak_at = 0;
    for (int i = root + 1; i < ep->last; i++) {
        if (weak >= 0 && i >= c->ed.part[weak].node1) {   /* it had words of its own: they stand for themselves */
            if (st->n > weak_at + 1) st->p[weak_at].node = -1;
            weak = -1;
        }
        while (part < c->ed.npart && c->ed.part[part].node0 <= i) {
            const md_part *d = &c->ed.part[part];
            if (d->node1 <= d->node0) { part++; continue; }
            if (d->copy >= 0) break;
            md_piece *q = md_piece_add(ui, st, "", 0);
            q->r = md_nodes_box(ui, d->node0, d->node1);
            q->b = d->b; q->e = d->e; q->unit = true; q->node = i; q->font = CUI_FONT_BODY; q->size = c->body;
            if (d->weak) { weak = part; weak_at = st->n - 1; }
            part++;
        }
        const cui_node *n = &ui->nodes[i];
        const md_paint *mp = cui__md_painted(n);
        if (mp) {
            for (int k = 0; k < mp->n; k++) {
                const md_seg *g = &mp->seg[k];
                cui_rect r = { n->rect.x + g->x, n->rect.y + (float)g->line * mp->f.lh, g->w, mp->f.lh };
                bool pic = (g->style & MS_IMAGE) != 0;
                if (pic && !g->u1) continue;
                md_piece_words(c, st, i, r, pic ? "" : g->p, pic ? 0 : g->len, cui__md_font_of(&mp->f, g->style), cui__md_size_of(&mp->f, g->style), g->lead ? mp->f.pad : 0, false, g->u0, g->u1);
            }
        } else if (part < c->ed.npart && c->ed.part[part].copy >= 0 && c->ed.part[part].node0 <= i && i < c->ed.part[part].node1) {
            int before = st->n;
            md_collect_code(c, st, i, &c->ed.copy[c->ed.part[part].copy]);
            if (st->n > before) part++;
        }
    }
    if (weak >= 0 && st->n > weak_at + 1) st->p[weak_at].node = -1;
    int m = 0;
    for (int k = 0; k < st->n; k++) if (st->p[k].node >= 0) st->p[m++] = st->p[k];
    st->n = m;
    if (ep->e.caret >= 0) md_collect_tail(c, st, ep->e.caret);
    for (int k = 0, eol = -1; k < st->n; k++) {
        int e = st->p[k].e;
        if (eol < e || (k && e < st->p[k - 1].e)) {
            const char *nl = e < c->len ? memchr(c->src + e, '\n', (size_t)(c->len - e)) : NULL;
            eol = nl ? (int)(nl - c->src) : c->len;
        }
        st->p[k].eol = eol;
    }
}

/* ---- offsets and places ---- */

static float md_piece_x(cui_ctx *ui, const md_edit_state *st, const md_piece *q, int off) {
    if (off <= q->b) return q->r.x + (q->unit || q->b == q->e ? 0 : q->pad);
    if (q->unit) return q->r.x + q->r.w;
    if (off >= q->e) off = q->e;
    return q->r.x + q->pad + md_edit_width(ui, q->font, q->size, q->code, st->text + q->text, off - q->b);
}

static bool md_same_row(const md_piece *a, const md_piece *b) { return a->node == b->node && fabsf(a->r.y - b->r.y) < 1.0f; }

/* the piece an offset is shown in: of two that meet there the later one, or upstream the earlier (a row's end). One that
 * is not shown goes to the end of what is before it on its line, else to what comes after */
static int md_piece_at(const md_edit_state *st, int off, bool upstream) {
    int in = -1, before = -1, after = -1;
    for (int k = 0; k < st->n; k++) {
        const md_piece *q = &st->p[k];
        if (q->b <= off && off <= q->e) {
            if (in < 0 || !upstream) in = k;
            if (off < q->e || upstream) break;
        } else if (q->e < off) before = k;
        else if (after < 0 && q->b > off) { after = k; if (in >= 0 || before >= 0) break; }
    }
    if (in >= 0) return in;
    if (before >= 0 && (off <= st->p[before].eol || after < 0)) return before;
    return after;
}

static md_edit_state *md_edit_find(cui_ctx *ui, const char *id_str) {
    md_edit_state *st = cui__state_lazy(ui, cui_make_id(ui, id_str ? id_str : "markdown") ^ MD_EDIT_SALT, sizeof(md_edit_state), false);
    return st && st->n && st->frame + 1 >= ui->frame ? st : NULL;
}
static int md_to_app(const md_edit_state *st, int off) { return off <= st->comp_at || !st->comp_len ? off : CUI_MAX(st->comp_at, off - st->comp_len); }
static int md_from_app(const md_edit_state *st, int off) { return off > st->comp_at && st->comp_len ? off + st->comp_len : off; }

static cui_rect md_caret_rect(cui_ctx *ui, const md_edit_state *st, int off, bool upstream, int *piece) {
    int k = md_piece_at(st, off, upstream);
    if (piece) *piece = k;
    if (k < 0) return (cui_rect){ 0, 0, 0, 0 };
    const md_piece *q = &st->p[k];
    float lh = cui__font_line_height(ui, q->font, q->size), h = q->unit && !q->len ? q->r.h : CUI_MIN(q->r.h, lh);
    if (h < 1) h = lh;   /* a picture that came out empty */
    return (cui_rect){ md_piece_x(ui, st, q, off), q->r.y + (q->r.h - h) * 0.5f, 1.5f, h };
}

bool cui_markdown_caret(cui_ctx *ui, const char *id, int offset, bool upstream, cui_rect *out) {
    md_edit_state *st = md_edit_find(ui, id);
    if (!st) return false;
    cui_rect r = md_caret_rect(ui, st, md_from_app(st, offset), upstream, NULL);
    r.x += st->dx; r.y += st->dy;
    if (out) *out = r;
    return true;
}

/* the offset in piece k nearest to x; upstream when it is also where the next row starts */
static cui_md_pos md_piece_pos(cui_ctx *ui, const md_edit_state *st, int k, float x) {
    const md_piece *q = &st->p[k];
    int off;
    if (q->unit) off = x < q->r.x + q->r.w * 0.5f ? q->b : q->e;
    else if (q->code) {
        off = 0;
        float at = x - q->r.x, was = 0;
        while (off < q->len) {
            int nx = cui__utf8_next(st->text + q->text, q->len, off);
            float w = cui__code_line_w(ui, q->size, st->text + q->text, nx);
            if (at < (was + w) * 0.5f) break;
            was = w;
            off = nx;
        }
        off += q->b;
    } else off = q->b + cui__text_hit(ui, q->font, q->size, st->text + q->text, q->len, x - q->r.x - q->pad);
    cui_md_pos r = { off, false };
    if (off == q->e && k + 1 < st->n && st->p[k + 1].b == off && !md_same_row(q, &st->p[k + 1])) r.upstream = true;
    r.offset = md_to_app(st, off);
    return r;
}

static int md_nearest(const md_edit_state *st, float x, float y) {
    int best = -1;
    float bd = 1e30f;
    for (int k = 0; k < st->n; k++) {
        const cui_rect *r = &st->p[k].r;
        float dy = y < r->y ? r->y - y : y > r->y + r->h ? y - r->y - r->h : 0, dx = x < r->x ? r->x - x : x > r->x + r->w ? x - r->x - r->w : 0;
        float d = dy * 1000.0f + dx;
        if (d < bd) { bd = d; best = k; }
    }
    return best;
}

bool cui_markdown_hit(cui_ctx *ui, const char *id, cui_vec2 at, cui_md_pos *out) {
    md_edit_state *st = md_edit_find(ui, id);
    if (!st) return false;
    float x = at.x - st->dx, y = at.y - st->dy;
    *out = md_piece_pos(ui, st, md_nearest(st, x, y), x);
    return true;
}

bool cui_markdown_row(cui_ctx *ui, const char *id, int offset, bool upstream, bool down, float want_x, cui_md_pos *out) {
    md_edit_state *st = md_edit_find(ui, id);
    if (!st) return false;
    float edge = down ? -1e30f : 1e30f, x = want_x - st->dx;
    if (offset >= 0) {   /* from the row the caret is on; else into the view from above or below */
        int k = md_piece_at(st, md_from_app(st, offset), upstream);
        if (k < 0) return false;
        edge = down ? st->p[k].r.y + st->p[k].r.h - 1 : st->p[k].r.y + 1;
    }
    int row = -1;
    for (int k = 0; k < st->n; k++) {   /* the next row: the nearest box wholly past the edge */
        const cui_rect *r = &st->p[k].r;
        if (down ? r->y >= edge && (row < 0 || r->y < st->p[row].r.y - 0.5f) : r->y + r->h <= edge && (row < 0 || r->y + r->h > st->p[row].r.y + st->p[row].r.h + 0.5f)) row = k;
    }
    if (row < 0) return false;
    float y0 = st->p[row].r.y, y1 = y0 + st->p[row].r.h, bd = 1e30f;
    int best = row;
    for (int k = 0; k < st->n; k++) {   /* and what is nearest on it */
        const cui_rect *r = &st->p[k].r;
        if (r->y + r->h * 0.5f < y0 || r->y + r->h * 0.5f > y1) continue;
        float d = x < r->x ? r->x - x : x > r->x + r->w ? x - r->x - r->w : 0;
        if (d < bd) { bd = d; best = k; }
    }
    *out = md_piece_pos(ui, st, best, x);
    return true;
}

bool cui_markdown_row_edge(cui_ctx *ui, const char *id, int offset, bool upstream, bool end, cui_md_pos *out) {
    md_edit_state *st = md_edit_find(ui, id);
    int k = st ? md_piece_at(st, md_from_app(st, offset), upstream) : -1;
    if (k < 0) return false;
    int best = k;
    for (int q = 0; q < st->n; q++)
        if (md_same_row(&st->p[q], &st->p[k]) && (end ? st->p[q].r.x >= st->p[best].r.x : st->p[q].r.x < st->p[best].r.x)) best = q;
    int off = end ? st->p[best].e : st->p[best].b;
    out->upstream = end && best + 1 < st->n && st->p[best + 1].b == off && !md_same_row(&st->p[best], &st->p[best + 1]);
    out->offset = md_to_app(st, off);
    return true;
}

int cui_markdown_stop(cui_ctx *ui, const char *id, int offset, int dir) {
    md_edit_state *st = md_edit_find(ui, id);
    if (!st) return -1;
    int off = md_from_app(st, offset);
    if (dir > 0 && st->comp_len && off == st->comp_at) off += st->comp_len;   /* over the composition, not into it */
    if (dir == 0) {
        int k = md_piece_at(st, off, false);
        const md_piece *q = &st->p[k];
        int at = off <= q->b ? q->b : off >= q->e || q->unit ? q->e : off;
        return md_to_app(st, at);
    }
    if (dir > 0) {
        for (int k = 0; k < st->n; k++) {
            const md_piece *q = &st->p[k];
            if (q->b > off) return md_to_app(st, q->b);
            if (q->e > off) return md_to_app(st, q->unit ? q->e : q->b + cui__utf8_next(st->text + q->text, q->len, off - q->b));
        }
        return -1;
    }
    for (int k = st->n - 1; k >= 0; k--) {
        const md_piece *q = &st->p[k];
        if (q->e < off) return md_to_app(st, q->e);
        if (q->b < off) return md_to_app(st, q->unit ? q->b : q->b + cui__utf8_prev(st->text + q->text, off - q->b));
    }
    return -1;
}

static int md_nearest_span(const float *e, int n, float v) {   /* the one of n [from, to] pairs v is in, or next to */
    for (int k = 0; k + 1 < n; k++) if (v < e[k * 2 + 2]) return k;
    return n - 1;
}

static int md_row_cell(const int *cell, int cols, int row, int col) {   /* where a cell's words begin; one not written: the last that is */
    for (int c = col; c >= 0; c--) if (cell[row * cols + c] >= 0) return cell[row * cols + c];
    return -1;
}

bool cui_markdown_block_at(cui_ctx *ui, const char *id, cui_vec2 at, float margin, cui_md_block_info *out) {
    md_edit_state *st = md_edit_find(ui, id);
    if (!st) return false;
    float x = at.x - st->dx, y = at.y - st->dy;
    for (int k = 0; k < st->bn; k++) {
        const md_placed *q = &st->b[k];
        cui_rect r = q->i.r;
        if (x < r.x - margin || x > r.x + r.w + margin || y < r.y - margin || y > r.y + r.h + margin) continue;
        *out = q->i;
        out->from = md_to_app(st, out->from);
        out->to = md_to_app(st, out->to);
        out->r.x += st->dx; out->r.y += st->dy;
        out->cell = out->last_row = out->last_col = out->from;
        if (q->i.rows && q->i.cols) {
            const float *ey = st->edge + q->edge, *ex = ey + q->i.rows * 2;
            const int *cell = st->cell + q->cell;
            int row = out->row = md_nearest_span(ey, q->i.rows, y), col = out->col = md_nearest_span(ex, q->i.cols, x), n = q->i.cols;
            out->row_r = (cui_rect){ out->r.x, ey[row * 2] + st->dy, r.w, ey[row * 2 + 1] - ey[row * 2] };
            out->col_r = (cui_rect){ ex[col * 2] + st->dx, out->r.y, ex[col * 2 + 1] - ex[col * 2], r.h };
            out->cell = md_to_app(st, md_row_cell(cell, n, row, col));
            out->last_row = md_to_app(st, md_row_cell(cell, n, q->i.rows - 1, col));
            out->last_col = md_to_app(st, md_row_cell(cell, n, row, n - 1));
        }
        return true;
    }
    return false;
}

/* ---- painting ---- */

static void md_paint_edit(cui_ctx *ui, cui_node *n, void *data) {
    md_edit_paint *ep = data;
    if (ep->paint) ep->paint(ui, n, ep->data);
    md_edit_state *st = cui_state(ui, ep->id, sizeof *st);
    cui_state_on_free(ui, ep->id, md_edit_free);
    cui_rect screen = cui__xform_rect(ui, n->rect);
    st->dx = screen.x - n->rect.x;
    st->dy = screen.y - n->rect.y;
    st->frame = ui->frame;
    int root = (int)(n - ui->nodes), cover_of = -1, cover = -1;
    md_edit_collect(ui, st, ep, root);
    md_blocks_collect(ui, st, &ep->c->ed);
    if (ep->e.sel_to <= ep->e.sel_from) return;
    for (int k = 0; k < st->n; k++) {
        const md_piece *q = &st->p[k];
        int a = CUI_MAX(q->b, ep->e.sel_from), b = CUI_MIN(q->e, ep->e.sel_to);
        if (a > b || (a == b && q->b != q->e)) continue;
        float x0 = a == q->b ? q->r.x : md_piece_x(ui, st, q, a), x1 = b == q->e ? q->r.x + q->r.w : md_piece_x(ui, st, q, b);
        if (q->unit) { x0 = q->r.x; x1 = q->r.x + q->r.w; }
        bool last = k + 1 >= st->n || !md_same_row(q, &st->p[k + 1]);
        if (last && ep->e.sel_to > q->e) x1 += 4;   /* the line's end is in it */
        if (x1 > x0) cui__sel_behind(ui, root, q->node, q->code, (cui_rect){ x0, q->r.y, x1 - x0, q->r.h }, ep->sel, &cover_of, &cover);
    }
}

static void md_paint_caret(cui_ctx *ui, cui_node *n, void *data) {
    const md_edit_paint *ep = data;
    md_edit_state *st = cui_state(ui, ep->id, sizeof *st);
    (void)n;
    if (ep->e.caret < 0 || !st->n) return;
    int k, comp = st->comp_len;
    for (int q = 0; q < st->n && comp; q++) {   /* the composition, underlined */
        const md_piece *p = &st->p[q];
        int a = CUI_MAX(p->b, st->comp_at), b = CUI_MIN(p->e, st->comp_at + comp);
        if (a >= b) continue;
        float x0 = md_piece_x(ui, st, p, a), x1 = md_piece_x(ui, st, p, b), fh = cui__font_line_height(ui, p->font, p->size);
        cui_draw_rect(ui, (cui_rect){ x0, p->r.y + (p->r.h + fh) * 0.5f - 1.5f, x1 - x0, 1.0f }, CUI_CORNERS(0), CUI_C(ui, FOREGROUND));
    }
    cui_rect r = md_caret_rect(ui, st, ep->e.caret, ep->e.upstream && !comp, &k);
    if (k < 0) return;
    if (ep->e.focused) {
        cui_rect s = cui__xform_rect(ui, r);
        cui_set_text_input_rect(ui, s);
    }
    double phase = cui__caret_phase(ui);
    bool shown = comp || !ep->e.focused || phase < 0.5 || cos(phase * 2.0 * CUI_PI / 1.06) > -0.3;
    if (!ep->e.focused) return;
    cui__caret_wake(ui);
    if (shown) cui_draw_rect(ui, (cui_rect){ roundf(r.x * ui->scale) / ui->scale - 0.5f, r.y, 1.5f, r.h }, CUI_CORNERS(0.75f), CUI_C(ui, FOREGROUND));
}

/* ---- opening and closing the build ---- */

const char *cui__md_edit_open(md_ctx *c, const char *text, int *len, const cui_md_edit *e) {
    md_edit_ctx *d = &c->ed;
    d->on = true;
    d->reveal = e->reveal > *len ? *len : e->reveal;
    d->mark_c = CUI_C(c->ui, TEXT_MUTED);
    int n = e->preedit ? (int)strlen(e->preedit) : 0, at = e->caret;
    if (!n || at < 0 || at > *len) return text;
    char *s = cui__frame_alloc(c->ui, (size_t)*len + (size_t)n + 1);
    memcpy(s, text, (size_t)at);
    memcpy(s + at, e->preedit, (size_t)n);
    memcpy(s + at + n, text + at, (size_t)(*len - at));
    *len += n;
    s[*len] = 0;
    d->comp_at = at;
    d->comp_len = n;
    if (d->reveal >= at) d->reveal += n;
    return s;
}

void cui__md_edit_close(md_ctx *c, int root, const cui_md_edit *e) {
    cui_ctx *ui = c->ui;
    int leaf = cui__leaf(ui, 0, CUI_PX(0), CUI_PX(0));   /* the last child: over the words */
    md_edit_paint *ep = cui__frame_alloc(ui, sizeof *ep);
    memset(ep, 0, sizeof *ep);
    ep->id = c->id ^ MD_EDIT_SALT;
    ep->c = cui__frame_alloc(ui, sizeof *c);
    *ep->c = *c;
    ep->e = *e;
    int n = c->ed.comp_len, at = c->ed.comp_at;
    if (n) {   /* offsets with the composition counted in; nothing is selected while composing */
        ep->e.caret = at + CUI_MAX(0, CUI_MIN(e->preedit_caret, n));
        ep->e.sel_from = ep->e.sel_to = 0;
    }
    if (ep->e.caret > c->len) ep->e.caret = c->len;
    ep->last = leaf;
    ep->paint = ui->nodes[root].paint;
    ep->data = ui->nodes[root].paint_data;
    ep->sel = ui->accent == CUI_ACCENT_NEUTRAL ? cui_alpha(cui_oklch(0.6f, 0.13f, 250, 1), 0.28f) : cui_alpha(CUI_C(ui, ACCENT), 0.26f);
    ui->nodes[root].paint = md_paint_edit;
    ui->nodes[root].paint_data = ep;
    ui->nodes[leaf].paint = md_paint_caret;
    ui->nodes[leaf].paint_data = ep;
}
