/* The Markdown view's HTML (cui_markdown_opts.html): the tags a README writes, among words and as blocks. The rest of
 * the view is cui_markdown.c; what the two share is cui_markdown.h. */
#include "cui_markdown.h"

/* ---- HTML's tags (cui_markdown_opts.html) ----
 * What a README writes, shown as GitHub shows it: blocks (<div align="center">, <p>, a <table> of cells, <details>,
 * headings) hold Markdown and lay it out; tags among words style them (<b>, <i>, <code>, <kbd>, <a href>, <img>, <br>);
 * comments and HTML's other tags are not shown. Anything else that looks like a tag ("Vec<T>", "a <b") stays text. */

static uint8_t md_tag_kind(const char *name) {
    static const struct { const char *n; uint8_t k; } tags[] = {
        { "a", HT_A }, { "b", HT_B }, { "strong", HT_B }, { "i", HT_I }, { "em", HT_I }, { "cite", HT_I }, { "var", HT_I },
        { "dfn", HT_I }, { "s", HT_S }, { "del", HT_S }, { "strike", HT_S }, { "code", HT_CODE }, { "kbd", HT_CODE },
        { "samp", HT_CODE }, { "tt", HT_CODE }, { "img", HT_IMG }, { "br", HT_BR },
        { "abbr", HT_HIDE }, { "big", HT_HIDE }, { "font", HT_HIDE }, { "ins", HT_HIDE }, { "mark", HT_HIDE }, { "q", HT_HIDE },
        { "small", HT_HIDE }, { "source", HT_HIDE }, { "span", HT_HIDE }, { "sub", HT_SUB }, { "sup", HT_SUP }, { "u", HT_HIDE },
        { "wbr", HT_HIDE }, { "input", HT_HIDE }, { "picture", HT_HIDE },
        { "address", HT_BLOCK }, { "article", HT_BLOCK }, { "aside", HT_BLOCK }, { "blockquote", HT_BLOCK }, { "center", HT_BLOCK },
        { "details", HT_BLOCK }, { "dd", HT_BLOCK }, { "div", HT_BLOCK }, { "dl", HT_BLOCK }, { "dt", HT_BLOCK },
        { "figcaption", HT_BLOCK }, { "figure", HT_BLOCK }, { "footer", HT_BLOCK }, { "h1", HT_BLOCK }, { "h2", HT_BLOCK },
        { "h3", HT_BLOCK }, { "h4", HT_BLOCK }, { "h5", HT_BLOCK }, { "h6", HT_BLOCK }, { "header", HT_BLOCK }, { "hr", HT_BLOCK },
        { "li", HT_BLOCK }, { "main", HT_BLOCK }, { "nav", HT_BLOCK }, { "ol", HT_BLOCK }, { "p", HT_BLOCK }, { "pre", HT_BLOCK },
        { "section", HT_BLOCK }, { "summary", HT_BLOCK }, { "table", HT_BLOCK }, { "tbody", HT_BLOCK }, { "td", HT_BLOCK },
        { "tfoot", HT_BLOCK }, { "th", HT_BLOCK }, { "thead", HT_BLOCK }, { "tr", HT_BLOCK }, { "ul", HT_BLOCK },
    };
    for (int k = 0; k < CUI_COUNTOF(tags); k++) if (!strcmp(name, tags[k].n)) return tags[k].k;
    return HT_NONE;
}

/* A tag of HTML's at s[i] (a '<') within s[0, n): "<name attrs>", "<name/>", "</name>" or "<!-- -->". The byte after
 * it, or -1: not one (text). A tag ends at the first '>' (a quoted one is not looked for) and takes no '<'. *no_end: a
 * comment's end was not found from there on (asked once per text, so many unended ones cost one look each) */
int cui__md_tag_at(const char *s, int n, int i, md_tag *t, int *no_end) {
    memset(t, 0, sizeof *t);
    int j = i + 1;
    if (j >= n) return -1;
    if (n - j >= 3 && s[j] == '!' && s[j + 1] == '-' && s[j + 2] == '-') {
        if (i >= *no_end) return -1;
        t->comment = true;
        t->kind = HT_HIDE;
        for (int k = j + 3; k + 2 < n; k++) if (s[k] == '-' && s[k + 1] == '-' && s[k + 2] == '>') return k + 3;
        *no_end = i;
        return -1;
    }
    if (s[j] == '/') { t->close = true; j++; }
    int ns = j;
    while (j < n && j - ns < (int)sizeof t->name - 1 &&
           ((s[j] >= 'a' && s[j] <= 'z') || (s[j] >= 'A' && s[j] <= 'Z') || (j > ns && s[j] >= '0' && s[j] <= '9'))) {
        t->name[j - ns] = (char)(s[j] >= 'A' && s[j] <= 'Z' ? s[j] + 32 : s[j]);
        j++;
    }
    if (j == ns || j >= n || !(s[j] == '>' || s[j] == '/' || md_ws((unsigned char)s[j]))) return -1;
    t->name[j - ns] = 0;
    t->kind = md_tag_kind(t->name);
    if (t->kind == HT_NONE) return -1;
    int as = j;
    while (j < n && j - i < MD_TAG_MAX && s[j] != '>' && s[j] != '<') j++;
    if (j >= n || s[j] != '>') return -1;
    int ae = j;
    while (ae > as && md_ws((unsigned char)s[ae - 1])) ae--;
    if (ae > as && s[ae - 1] == '/') { t->self = true; ae--; }
    t->attrs = s + as;
    t->alen = ae - as;
    return j + 1;
}

/* an attribute's value (quoted or not; "" for one with none): false when the tag has none of that name */
static bool md_attr(const md_tag *t, const char *key, const char **v, int *vl) {
    const char *s = t->attrs;
    int n = t->alen, i = 0, kl = (int)strlen(key);
    while (i < n) {
        while (i < n && (md_ws((unsigned char)s[i]) || s[i] == '/')) i++;
        int ns = i;
        while (i < n && !md_ws((unsigned char)s[i]) && s[i] != '=' && s[i] != '/') i++;
        int ne = i;
        while (i < n && md_ws((unsigned char)s[i])) i++;
        const char *val = s + ne;
        int vlen = 0;
        if (i < n && s[i] == '=') {
            i++;
            while (i < n && md_ws((unsigned char)s[i])) i++;
            if (i < n && (s[i] == '"' || s[i] == '\'')) {
                char q = s[i++];
                int vs = i;
                while (i < n && s[i] != q) i++;
                val = s + vs; vlen = i - vs;
                if (i < n) i++;
            } else {
                int vs = i;
                while (i < n && !md_ws((unsigned char)s[i])) i++;
                val = s + vs; vlen = i - vs;
            }
        }
        if (ne - ns == kl) {
            bool same = true;
            for (int k = 0; k < kl && same; k++) same = (s[ns + k] | 32) == key[k];
            if (same) { *v = val; *vl = vlen; return true; }
        }
    }
    return false;
}

/* width="96" (points) or "50%" (of whole); -1 none or not a size */
static float md_attr_size(const md_tag *t, const char *key, float whole) {
    const char *v;
    int vl, k = 0;
    if (!md_attr(t, key, &v, &vl) || vl <= 0 || vl > 16) return -1;
    float x = 0;
    while (k < vl && v[k] >= '0' && v[k] <= '9') x = x * 10 + (float)(v[k++] - '0');
    if (k == 0) return -1;
    if (k < vl && v[k] == '.') { k++; while (k < vl && v[k] >= '0' && v[k] <= '9') k++; }
    if (k < vl && v[k] == '%') return whole * CUI_MIN(x, 100.0f) / 100.0f;
    return x;
}

/* align="center" and the like as a text alignment; inherit when it says none */
static uint8_t md_attr_align(const md_tag *t, uint8_t inherit) {
    const char *v;
    int vl;
    if (!strcmp(t->name, "center")) return CUI_TEXT_CENTER;
    if (!md_attr(t, "align", &v, &vl)) return inherit;
    if (vl == 6 && !strncmp(v, "center", 6)) return CUI_TEXT_CENTER;
    if (vl == 5 && !strncmp(v, "right", 5)) return CUI_TEXT_RIGHT;
    if ((vl == 4 && !strncmp(v, "left", 4)) || (vl == 7 && !strncmp(v, "justify", 7))) return CUI_TEXT_LEFT;
    return inherit;
}

/* a tag among words: the token it makes. open[]: <b>, <i>, <s>, <code>, <sup>, <sub> open now (a closing one with none open does
 * nothing); *a: the open <a>'s link, -1 none (links do not nest) */
void cui__md_inline_tag(md_toks *T, const md_tag *g, const char *at, md_link *links, int *nl, int cap, int *open, int *a) {
    int k = g->kind;
    if (k == HT_BR) { if (!g->close) md_add(T, TK_BR, at, 0); return; }
    if (k >= HT_B && k <= HT_SUB) {
        int q = k - HT_B;
        if (g->self) return;
        if (!g->close) { md_tok *t = md_add(T, TK_TAG, at, 0); if (t) { t->post[q]++; open[q]++; } }
        else if (open[q] > 0) { md_tok *t = md_add(T, TK_TAG, at, 0); if (t) { t->pre[q]++; open[q]--; } }
        return;
    }
    const char *v, *alt;
    int vl, al;
    if (k == HT_A && g->close && *a >= 0) {
        md_tok *t = md_add(T, TK_LCLOSE, at, 0);
        if (t) t->link = *a;
        *a = -1;
    } else if (k == HT_A && !g->close && !g->self && *a < 0 && *nl < cap && md_attr(g, "href", &v, &vl) && vl > 0) {
        md_tok *t = md_add(T, TK_LOPEN, at, 0);
        if (!t) return;
        t->hidden = 1;
        links[*nl] = (md_link){ .url = v, .len = vl };
        t->link = *a = (*nl)++;
    } else if (k == HT_IMG && !g->close && *nl < cap && md_attr(g, "src", &v, &vl) && vl > 0) {   /* its alt text, or its source */
        if (!md_attr(g, "alt", &alt, &al) || al <= 0) { alt = v; al = vl; }
        md_tok *t = md_add(T, TK_IMG, alt, al);
        if (!t) return;
        links[*nl] = (md_link){ .url = v, .len = vl, .image = true };
        t->link = (*nl)++;
    }
}

/* T (its indent gone) starts with a block tag of HTML's, a closing one or a comment: an HTML block */
bool cui__md_html_start(md_line T) {
    if (T.len < 3 || T.s[0] != '<') return false;
    md_tag t;
    int no_end = T.len + 1;
    if (cui__md_tag_at(T.s, T.len, 0, &t, &no_end) > 0) return t.comment || t.kind == HT_BLOCK;
    return T.len >= 4 && !memcmp(T.s, "<!--", 4);   /* a comment going on past its line */
}

/* ---- HTML's blocks (cui_markdown_opts.html) ---- */

/* the app's picture, placed as the box aligns its text (left as it always was: no box around it) */
bool cui__md_picture_box(md_ctx *c, const md_box *b, const char *src, int sl, const char *alt, int al, float max_w) {
    cui_ctx *ui = c->ui;
    if (b->align != CUI_TEXT_CENTER && b->align != CUI_TEXT_RIGHT) return c->image(ui, c->image_user, src, sl, alt, al, max_w);
    int box = cui__node_new(ui, 0);
    ui->nodes[box].w = CUI_FILL;
    ui->nodes[box].align = b->align == CUI_TEXT_CENTER ? CUI_ALIGN_CENTER : CUI_ALIGN_END;
    cui__open(ui, box);
    bool drawn = c->image(ui, c->image_user, src, sl, alt, al, max_w);
    cui__close(ui);
    return drawn;
}

/* a paragraph that is one <img> (in an <a>, or a <picture> with its <source>s): the app's picture, at most its width=
 * wide. False: not one, or the app declined it (its alt text then) */
bool cui__md_html_picture(md_ctx *c, const md_box *b, const md_line *L, int n) {
    md_line T = md_trim(L[0]);
    if (!c->image || T.len < 5 || T.s[0] != '<') return false;
    int len;
    const char *s = cui__md_join(c, L, n, &len);
    md_tag t, img;
    memset(&img, 0, sizeof img);
    bool got = false;
    int no_end = len + 1;
    for (int i = 0; i < len;) {
        if (md_ws((unsigned char)s[i])) { i++; continue; }
        int e = s[i] == '<' ? cui__md_tag_at(s, len, i, &t, &no_end) : -1;
        if (e < 0 || (t.kind != HT_IMG && t.kind != HT_A && t.kind != HT_HIDE && t.kind != HT_SUP && t.kind != HT_SUB)) return false;   /* words, or a tag that shows */
        if (t.kind == HT_IMG && !t.close) {
            if (got) return false;   /* two: pictures among words */
            img = t;
            got = true;
        }
        i = e;
    }
    const char *src, *alt = "";
    int sl, al = 0;
    if (!got || !md_attr(&img, "src", &src, &sl) || sl <= 0) return false;
    if (!md_attr(&img, "alt", &alt, &al)) al = 0;
    float w = md_attr_size(&img, "width", b->w);
    return cui__md_picture_box(c, b, src, sl, alt, al, w > 0 ? CUI_MIN(w, b->w) : b->w);
}

typedef struct { md_tag tag; md_pos in, ie, at, end; } md_el;   /* an element: its open tag, its inside [in, ie), itself [at, end) */

/* the next tag of HTML's from p up to q (a tag does not cross a line): it, where it starts and the byte after it.
 * False: none, or the view's scan (MD_HTML_SCAN) spent */
static bool md_next_tag(md_ctx *c, const md_line *L, int n, md_pos p, md_pos q, md_tag *t, md_pos *at, md_pos *after) {
    for (int li = p.li; li < n && li <= q.li; li++) {
        const char *s = L[li].s;
        int from = li == p.li ? p.col : 0, to = li == q.li ? CUI_MIN(q.col, L[li].len) : L[li].len, no_end = to + 1;
        if (c->html_scan <= 0) return false;
        c->html_scan -= to - from + 1;
        for (int k = from; k < to; k++) {
            const char *lt = memchr(s + k, '<', (size_t)(to - k));
            if (!lt) break;
            k = (int)(lt - s);
            int e = cui__md_tag_at(s, to, k, t, &no_end);
            if (e > 0) { *at = (md_pos){ li, k }; *after = (md_pos){ li, e }; return true; }
        }
    }
    return false;
}

/* where an element whose open tag ends at p closes, up to q: the start of its closing tag (*ie) and the byte after it
 * (*end), nested ones of its name counted. Not closed (or the scan spent): at the first blank line after its tag, or q */
static void md_html_end(md_ctx *c, const md_line *L, int n, const char *name, md_pos p, md_pos q, md_pos *ie, md_pos *end) {
    int depth = 1;
    md_tag t;
    md_pos at, after, cur = p;
    while (md_next_tag(c, L, n, cur, q, &t, &at, &after)) {
        cur = after;
        if (t.comment || t.self || strcmp(t.name, name)) continue;
        if (!t.close) depth++;
        else if (--depth == 0) { *ie = at; *end = after; return; }
    }
    for (int li = p.li + 1; li < n && li < q.li; li++)
        if (md_blank(L[li])) { *ie = *end = (md_pos){ li, 0 }; return; }
    *ie = *end = q;
}

/* the lines of [p, q) as a line list of their own (frame memory) */
static md_line *md_slice(md_ctx *c, const md_line *L, int n, md_pos p, md_pos q, int *count) {
    *count = 0;
    if (n <= 0) return NULL;
    if (q.li >= n) q = (md_pos){ n - 1, L[n - 1].len };
    if (p.li >= n || p.li > q.li || (p.li == q.li && p.col >= q.col)) return NULL;
    int k = q.li - p.li + 1;
    md_line *out = cui__frame_alloc(c->ui, sizeof(md_line) * (size_t)k);
    for (int i = 0; i < k; i++) {
        md_line x = L[p.li + i];
        if (p.li + i == q.li && q.col < x.len) x.len = q.col;
        if (i == 0) x = md_skip(x, p.col);
        out[i] = x;
    }
    *count = k;
    return out;
}

/* the lines with words in them joined as one paragraph's (a heading's, a summary's); NULL none */
static const char *md_html_text(md_ctx *c, const md_line *in, int nl, int *len) {
    md_line *keep = cui__frame_alloc(c->ui, sizeof(md_line) * (size_t)(nl + 1));
    int k = 0;
    for (int q = 0; q < nl; q++) if (!md_blank(in[q])) keep[k++] = in[q];
    return k ? cui__md_join(c, keep, k, len) : NULL;
}

static bool md_name_in(const char *name, const char *names) {   /* names: " a b c " */
    size_t k = strlen(name);
    for (const char *p = strstr(names, name); p; p = strstr(p + 1, name))
        if (p > names && p[-1] == ' ' && p[k] == ' ') return true;
    return false;
}

/* the elements named in want (" tr ") between p and q, in order; the insides of those named in into (" tbody ") are
 * looked through, other elements passed over whole */
static int md_html_children(md_ctx *c, const md_line *L, int n, md_pos p, md_pos q, const char *want, const char *into, md_el *out, int cap) {
    int k = 0;
    md_tag t;
    md_pos at, after, cur = p;
    while (k < cap && md_next_tag(c, L, n, cur, q, &t, &at, &after)) {
        cur = after;
        if (t.close || t.comment || t.self || t.kind != HT_BLOCK || (into && md_name_in(t.name, into))) continue;
        md_pos ie, end;
        md_html_end(c, L, n, t.name, after, q, &ie, &end);
        if (md_name_in(t.name, want)) out[k++] = (md_el){ t, after, ie, at, end };
        cur = end;
    }
    return k;
}

typedef struct { cui_color c; bool first, stacked; } md_cells_paint;
/* a table row's lines: above it (not the first row's), and between its cells (stacked: across, between them) */
static void md_paint_cells(cui_ctx *ui, cui_node *n, void *data) {
    md_cells_paint *p = data;
    cui_rect r = n->rect;
    if (!p->first) cui_draw_rect(ui, (cui_rect){ r.x, r.y, r.w, 1 }, CUI_CORNERS(0), p->c);
    for (int k = n->first; k >= 0 && ui->nodes[k].next >= 0; k = ui->nodes[k].next) {
        cui_rect a = ui->nodes[k].rect;
        if (p->stacked) cui_draw_rect(ui, (cui_rect){ r.x, a.y + a.h, r.w, 1 }, CUI_CORNERS(0), p->c);
        else cui_draw_rect(ui, (cui_rect){ a.x + a.w, r.y, 1, r.h }, CUI_CORNERS(0), p->c);
    }
}

/* <table>: its rows (in <thead>, <tbody> too) side by side cells, each laid out from its Markdown; a cell's width= sets
 * its column's (the first that says one), the rest share what is left. Too narrow for that: one cell under another */
static float md_html_table(md_ctx *c, const md_box *b, const md_line *L, int n, md_pos from, md_pos to) {
    cui_ctx *ui = c->ui;
    md_el *rows = cui__frame_alloc(ui, sizeof(md_el) * MD_HTML_ROWS);
    int nr = md_html_children(c, L, n, from, to, " tr ", " thead tbody tfoot ", rows, MD_HTML_ROWS);
    if (!nr) return 0;
    md_el cells[MD_MAX_COLS];
    float u = c->u, avail = b->w - 2, padx = 12 * u, pady = 8 * u, spec[MD_MAX_COLS], colw[MD_MAX_COLS];
    int ncols = 0;
    for (int k = 0; k < MD_MAX_COLS; k++) spec[k] = -1;
    for (int r = 0; r < nr; r++) {
        int nc = md_html_children(c, L, n, rows[r].in, rows[r].ie, " td th ", NULL, cells, MD_MAX_COLS);
        for (int k = 0; k < nc; k++) if (spec[k] < 0) spec[k] = md_attr_size(&cells[k].tag, "width", avail);
        ncols = CUI_MAX(ncols, nc);
    }
    if (!ncols) return 0;
    float fixed = 0, sum = 0;
    int loose = 0;
    for (int k = 0; k < ncols; k++) { if (spec[k] > 0) fixed += spec[k]; else loose++; }
    float scale = fixed > avail ? avail / fixed : 1, rest = loose ? CUI_MAX(0.0f, avail - fixed * scale) / (float)loose : 0;
    for (int k = 0; k < ncols; k++) { colw[k] = spec[k] > 0 ? spec[k] * scale : rest; sum += colw[k]; }
    if (sum > 0 && sum < avail) for (int k = 0; k < ncols; k++) colw[k] *= avail / sum;
    bool stacked = false;
    for (int k = 0; k < ncols; k++) stacked |= ncols > 1 && colw[k] < 160 * u;
    int tbl = cui__node_new(ui, 0);
    cui_node *tn = &ui->nodes[tbl];
    tn->w = CUI_FILL;
    tn->border = 1;
    tn->border_color = c->rule_c;
    tn->radius = CUI_CORNERS(6 * u);
    cui__open(ui, tbl);
    for (int r = 0; r < nr; r++) {
        int nc = md_html_children(c, L, n, rows[r].in, rows[r].ie, " td th ", NULL, cells, MD_MAX_COLS);
        int row = cui__node_new(ui, 0);
        cui_node *rn = &ui->nodes[row];
        rn->w = CUI_FILL;
        rn->dir = stacked ? CUI_COLUMN : CUI_ROW;
        md_cells_paint *pp = cui__frame_alloc(ui, sizeof *pp);
        pp->c = c->rule_c;
        pp->first = r == 0;
        pp->stacked = stacked;
        rn->paint = md_paint_cells;
        rn->paint_data = pp;
        cui__open(ui, row);
        for (int k = 0; k < (stacked ? nc : ncols); k++) {
            float cw = stacked ? avail : colw[k];
            int cell = cui__node_new(ui, 0);
            cui_node *cn = &ui->nodes[cell];
            cn->w = stacked ? CUI_FILL : CUI_PX(cw);
            cn->pad[0] = cn->pad[2] = pady;
            cn->pad[1] = cn->pad[3] = padx;
            const char *v;
            int vl;
            if (k < nc && md_attr(&cells[k].tag, "valign", &v, &vl))   /* (a row centers its cells, as HTML does) */
                cn->self_align = vl == 3 && !strncmp(v, "top", 3) ? CUI_ALIGN_START : vl == 6 && !strncmp(v, "bottom", 6) ? CUI_ALIGN_END : 0;
            cui__open(ui, cell);
            if (k < nc) {
                bool th = !strcmp(cells[k].tag.name, "th");   /* a header cell: centered and bold, as a browser draws it */
                md_box cb = { cw - 2 * padx, b->depth + 1, false, b->fg, md_attr_align(&cells[k].tag, th ? CUI_TEXT_CENTER : CUI_TEXT_START), th };
                int nl;
                md_line *in = md_slice(c, L, n, cells[k].in, cells[k].ie, &nl);
                cui__md_blocks(c, in, nl, &cb);
            }
            cui__close(ui);
        }
        cui__close(ui);
    }
    cui__close(ui);
    return b->w;
}

/* <ul>, <ol>: each <li> a row with its bullet, or its number (<ol start=> the first) */
static float md_html_list(md_ctx *c, const md_box *b, const md_tag *t, const md_line *L, int n, md_pos from, md_pos to) {
    cui_ctx *ui = c->ui;
    md_el *items = cui__frame_alloc(ui, sizeof(md_el) * MD_HTML_ROWS);
    int k = md_html_children(c, L, n, from, to, " li ", NULL, items, MD_HTML_ROWS);
    if (!k) return 0;
    bool ordered = t->name[0] == 'o';
    int start = 1, vl;
    const char *v;
    if (ordered && md_attr(t, "start", &v, &vl) && vl > 0 && vl < 9) {
        start = 0;
        for (int q = 0; q < vl && v[q] >= '0' && v[q] <= '9'; q++) start = start * 10 + (v[q] - '0');
    }
    md_font f = cui__md_body(c);
    float u = c->u, colw = 18 * u;
    if (ordered) colw = CUI_MAX(colw, cui__text_width(ui, f.reg, f.size, cui__frame_printf(ui, "%d.", start + k - 1), -1, true) + 9 * u);
    int list = cui__node_new(ui, 0);
    ui->nodes[list].w = CUI_FILL;
    ui->nodes[list].gap = (c->compact ? 3 : 4) * u;
    cui__open(ui, list);
    for (int i = 0; i < k; i++) {
        int row = cui__node_new(ui, 0);
        ui->nodes[row].dir = CUI_ROW;
        ui->nodes[row].align = CUI_ALIGN_START;
        ui->nodes[row].w = CUI_FILL;
        cui__open(ui, row);
        int mk = cui__leaf(ui, 0, CUI_PX(colw), CUI_PX(f.lh));
        md_mark_paint *mp = cui__frame_alloc(ui, sizeof *mp);
        memset(mp, 0, sizeof *mp);
        mp->kind = ordered;
        mp->depth = b->depth;
        mp->c = c->marker_c;
        mp->f = f;
        if (ordered) mp->num = cui__frame_printf(ui, "%d.", start + i);
        ui->nodes[mk].paint = cui__md_paint_marker;
        ui->nodes[mk].paint_data = mp;
        int col = cui__node_new(ui, 0);
        ui->nodes[col].w = CUI_FILL;
        cui__open(ui, col);
        md_box ib = *b;
        ib.depth = b->depth + 1;
        ib.w = b->w - colw;
        ib.tight = true;
        int nl;
        md_line *in = md_slice(c, L, n, items[i].in, items[i].ie, &nl);
        cui__md_blocks(c, in, nl, &ib);
        cui__close(ui);
        cui__close(ui);
    }
    cui__close(ui);
    return b->w;
}

/* <details>: its <summary> a row with a chevron that opens and closes the rest (open= at first, as GitHub has it),
 * the rest folding in and out. Kept by where the element starts in the text */
typedef struct { cui_spring t; float hover, content_h; bool init, open; } md_details_state;
static float md_html_details(md_ctx *c, const md_box *b, const md_tag *t, const md_line *L, int n, md_pos from, md_pos to) {
    cui_ctx *ui = c->ui;
    float u = c->u;
    md_el sum;
    bool has_sum = md_html_children(c, L, n, from, to, " summary ", NULL, &sum, 1) == 1;
    int off = from.li < n ? L[from.li].off + from.col : 0;
    cui_id id = cui__hash(&off, sizeof off, c->id ^ 0xDE7A11u);
    md_details_state *st = cui_state(ui, id, sizeof *st);
    const char *v;
    int vl;
    if (!st->init) { st->open = md_attr(t, "open", &v, &vl); st->t.x = st->open ? 1.0f : 0.0f; st->init = true; }
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    if (r.clicked) st->open = !st->open;
    cui__spring(ui, &st->t, st->open ? 1.0f : 0.0f, CUI__SPRING_EXPAND);
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    float k = cui__clampf(st->t.x, 0, 1);
    md_box ib = *b;
    ib.depth = b->depth + 1;
    ib.tight = false;
    ib.align = md_attr_align(t, b->align);
    int wrap = cui__node_new(ui, 0);
    ui->nodes[wrap].w = CUI_FILL;
    cui__open(ui, wrap);
    md_font f = cui__md_make_font(c, c->body, CUI_FONT_MEDIUM, CUI_FONT_MEDIUM, c->compact ? 1.5f : 1.6f);
    int head = cui__node_new(ui, id);
    cui_node *hn = &ui->nodes[head];
    hn->dir = CUI_ROW;
    hn->align = CUI_ALIGN_START;
    hn->gap = 4 * u;
    hn->w = CUI_FILL;
    cui__mark_interactive(ui, head, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, head);
    int chev = cui__node_new(ui, 0);
    cui_node *cv = &ui->nodes[chev];
    cv->w = CUI_PX(16 * u);
    cv->h = CUI_PX(f.lh);
    cv->dir = CUI_STACK;
    cv->align = CUI_ALIGN_CENTER;
    cv->justify = CUI_JUSTIFY_CENTER;
    cui__open(ui, chev);
    cui__chevron_node(ui, (k - 1.0f) * CUI_PI * 0.5f, 14 * u, cui_mix(c->marker_c, b->fg, st->hover));   /* right, then down */
    cui__close(ui);
    int words = cui__node_new(ui, 0);
    ui->nodes[words].w = CUI_FILL;
    cui__open(ui, words);
    int nl, len;
    md_line *in = has_sum ? md_slice(c, L, n, sum.in, sum.ie, &nl) : NULL;
    const char *s = in ? md_html_text(c, in, nl, &len) : NULL;
    if (!s) { s = cui__details_text(ui); len = (int)strlen(s); }   /* (a browser's word for a summary not given) */
    cui__md_inline_block(c, s, len, &f, b->fg, false, b->w - 20 * u, CUI_TEXT_START);
    cui__close(ui);
    cui__close(ui);
    cui__focus_ring(ui, head, r.focus_visible ? 1.0f : 0.0f);
    if (k <= 0.001f && !st->open) { cui__close(ui); return b->w; }
    cui_id cid = id ^ 0xC0u;
    cui_rect cr = cui__prev_rect(ui, cid);
    if (cr.h > 0) st->content_h = cr.h;
    int clip = cui__node_new(ui, 0);
    cui_node *cn = &ui->nodes[clip];
    cn->flags |= CUI_NF_CLIP;
    cn->w = CUI_FILL;
    if (k < 0.999f && st->content_h > 0) cn->h = CUI_PX(st->content_h * k);
    cn->opacity = CUI_MAX(0.001f, k);
    cui__open(ui, clip);
    int content = cui__node_new(ui, cid);
    ui->nodes[content].w = CUI_FILL;
    ui->nodes[content].pad[0] = 8 * u;
    ui->nodes[content].ty = (1.0f - k) * -6;
    cui__open(ui, content);
    bool closing = !st->open;
    if (closing) cui_push_disabled(ui, true);   /* (what folds away takes no clicks) */
    if (has_sum) {   /* around its summary */
        in = md_slice(c, L, n, from, sum.at, &nl);
        cui__md_blocks(c, in, nl, &ib);
        in = md_slice(c, L, n, sum.end, to, &nl);
        cui__md_blocks(c, in, nl, &ib);
    } else {
        in = md_slice(c, L, n, from, to, &nl);
        cui__md_blocks(c, in, nl, &ib);
    }
    if (closing) cui_pop_disabled(ui);
    cui__close(ui);
    cui__close(ui);
    cui__close(ui);
    return b->w;
}

/* an element that starts a block, laid out from the Markdown inside it [from, to) */
static float md_html_element(md_ctx *c, const md_box *b, const md_tag *t, const md_line *L, int n, md_pos from, md_pos to) {
    cui_ctx *ui = c->ui;
    const char *name = t->name;
    int nl, len;
    md_line *in = md_slice(c, L, n, from, to, &nl);
    md_box ib = *b;
    ib.depth = b->depth + 1;
    ib.tight = false;
    ib.align = md_attr_align(t, b->align);
    float u = c->u;
    if (!strcmp(name, "table")) return md_html_table(c, &ib, L, n, from, to);
    if (!strcmp(name, "ul") || !strcmp(name, "ol")) return md_html_list(c, b, t, L, n, from, to);
    if (!strcmp(name, "details")) return md_html_details(c, b, t, L, n, from, to);
    if ((name[0] == 'h' && name[1] >= '1' && name[1] <= '6' && !name[2]) || !strcmp(name, "summary")) {   /* (a summary out of a details) */
        const char *s = md_html_text(c, in, nl, &len);
        if (!s) return 0;
        if (name[0] == 'h') return cui__md_heading(c, &ib, name[1] - '0', s, len, false);
        md_font f = cui__md_make_font(c, c->body, CUI_FONT_MEDIUM, CUI_FONT_MEDIUM, c->compact ? 1.5f : 1.6f);
        return cui__md_inline_block(c, s, len, &f, b->fg, false, ib.w, ib.align);
    }
    if (!strcmp(name, "pre")) {   /* its text as code: a <code> around it and the new line after <pre> gone */
        md_tag ct;
        int no_end = nl ? in[0].len + 1 : 0, e;
        if (nl && (e = cui__md_tag_at(in[0].s, in[0].len, 0, &ct, &no_end)) > 0 && ct.kind == HT_CODE && !ct.close) in[0] = md_skip(in[0], e);
        if (nl && md_blank(in[0])) { in++; nl--; }
        if (nl && in[nl - 1].len >= 7 && !memcmp(in[nl - 1].s + in[nl - 1].len - 7, "</code>", 7)) in[nl - 1].len -= 7;
        if (nl && md_blank(in[nl - 1])) nl--;
        md_line none = { "", 0, 0 };
        return cui__md_code(c, in, nl, 0, none);
    }
    int node = cui__node_new(ui, 0);
    cui_node *nn = &ui->nodes[node];
    nn->w = CUI_FILL;
    if (!strcmp(name, "blockquote")) {   /* a rail, as "> " has */
        cui_color *rc = cui__frame_alloc(ui, sizeof *rc);
        *rc = c->rail_c;
        nn->pad[3] = 14 * u;
        nn->paint = cui__md_paint_rail;
        nn->paint_data = rc;
        ib.w -= 14 * u;
        ib.fg = c->fg2;
    }
    cui__open(ui, node);
    if (!strcmp(name, "li")) {   /* a bullet, as "- " has */
        md_font f = cui__md_body(c);
        nn->dir = CUI_ROW;
        nn->align = CUI_ALIGN_START;
        int mk = cui__leaf(ui, 0, CUI_PX(18 * u), CUI_PX(f.lh));
        md_mark_paint *mp = cui__frame_alloc(ui, sizeof *mp);
        memset(mp, 0, sizeof *mp);
        mp->depth = b->depth;
        mp->c = c->marker_c;
        mp->f = f;
        ui->nodes[mk].paint = cui__md_paint_marker;
        ui->nodes[mk].paint_data = mp;
        int col = cui__node_new(ui, 0);
        ui->nodes[col].w = CUI_FILL;
        cui__open(ui, col);
        ib.w -= 18 * u;
        cui__md_blocks(c, in, nl, &ib);
        cui__close(ui);
    } else cui__md_blocks(c, in, nl, &ib);
    cui__close(ui);
    return b->w;
}

/* the tag at T (cui__md_html_start) shows something: not a comment, a closing tag or an empty element (<hr> aside) */
bool cui__md_html_shows(md_line T) {
    md_tag t;
    int no_end = T.len + 1;
    if (cui__md_tag_at(T.s, T.len, 0, &t, &no_end) < 0) return false;
    return !t.comment && !t.close && (!t.self || !strcmp(t.name, "hr"));
}

/* the HTML block at L[i]'s byte col (cui__md_html_start): built, and *end the byte after it (the rest of that line is the next
 * block's). A comment or a stray closing tag shows nothing */
/* where that block ends, nothing built */
md_pos cui__md_html_extent(md_ctx *c, const md_line *L, int n, int i, int col) {
    md_tag t;
    int no_end = L[i].len + 1, e = cui__md_tag_at(L[i].s, L[i].len, col, &t, &no_end);
    if (e < 0) {
        for (int li = i + 1; li < n; li++)
            for (int k = 0; k + 2 < L[li].len; k++) if (!memcmp(L[li].s + k, "-->", 3)) return (md_pos){ li, k + 3 };
        return (md_pos){ n, 0 };
    }
    md_pos end = { i, e }, ie;
    if (!t.comment && !t.close && !t.self && strcmp(t.name, "hr")) md_html_end(c, L, n, t.name, end, (md_pos){ n, 0 }, &ie, &end);
    return end;
}

float cui__md_html_block(md_ctx *c, const md_box *b, const md_line *L, int n, int i, int col, md_pos *end) {
    md_tag t;
    int no_end = L[i].len + 1;
    int e = cui__md_tag_at(L[i].s, L[i].len, col, &t, &no_end);
    if (e < 0) {   /* a comment going on past its line: to its "-->", or the end */
        *end = (md_pos){ n, 0 };
        if (L[i].len - col < 4 || memcmp(L[i].s + col, "<!--", 4)) { *end = (md_pos){ i, col + 1 }; return 0; }
        for (int li = i + 1; li < n; li++) {
            const char *s = L[li].s;
            for (int k = 0; k + 2 < L[li].len; k++)
                if (s[k] == '-' && s[k + 1] == '-' && s[k + 2] == '>') { *end = (md_pos){ li, k + 3 }; return 0; }
        }
        return 0;
    }
    *end = (md_pos){ i, e };
    if (t.comment || t.close) return 0;
    if (!strcmp(t.name, "hr")) {
        int r = cui__leaf(c->ui, 0, CUI_FILL, CUI_PX(1));
        c->ui->nodes[r].bg = c->rule_c;
        return 0;
    }
    if (t.self) return 0;
    md_pos ie, from = *end;
    md_html_end(c, L, n, t.name, from, (md_pos){ n, 0 }, &ie, end);
    return md_html_element(c, b, &t, L, n, from, ie);
}
