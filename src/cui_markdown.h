/* The Markdown view's own parts that its files share: cui_markdown.c (blocks, inline Markdown, layout),
 * cui_markdown_html.c (the HTML a README writes, cui_markdown_opts.html) and cui_markdown_edit.c (a caret and a selection
 * in the text, cui_markdown_opts.edit). Nothing here is the library's API. */
#ifndef CUI_MARKDOWN_H
#define CUI_MARKDOWN_H
#include "cui_internal.h"

#define MD_MAX_COLS 32       /* table columns beyond this are dropped */

/* ---- lines ---- */
typedef struct { const char *s; int len, off; } md_line;   /* off: byte offset of s in the text */

static inline bool md_sp(char c) { return c == ' ' || c == '\t'; }

static inline int md_indent(md_line L, int *bytes) {
    int col = 0, i = 0;
    while (i < L.len && md_sp(L.s[i])) { col = L.s[i] == '\t' ? (col / 4 + 1) * 4 : col + 1; i++; }
    if (bytes) *bytes = i;
    return col;
}
static inline bool md_blank(md_line L) {
    for (int i = 0; i < L.len; i++) if (!md_sp(L.s[i])) return false;
    return true;
}
static inline md_line md_skip(md_line L, int bytes) {
    if (bytes > L.len) bytes = L.len;
    L.s += bytes; L.len -= bytes; L.off += bytes;
    return L;
}
static inline md_line md_strip_cols(md_line L, int cols) {
    int col = 0, i = 0;
    while (i < L.len && col < cols && md_sp(L.s[i])) { col = L.s[i] == '\t' ? (col / 4 + 1) * 4 : col + 1; i++; }
    return md_skip(L, i);
}
static inline md_line md_trim(md_line L) {
    int b;
    md_indent(L, &b);
    L = md_skip(L, b);
    while (L.len > 0 && md_sp(L.s[L.len - 1])) L.len--;
    return L;
}
static inline bool md_has(md_line L, char c) { return L.len > 0 && memchr(L.s, c, (size_t)L.len) != NULL; }

/* ---- inline tokens ---- */
typedef struct {
    const char *url; int len;
    bool www, pending, autolink, image;
    bool mail, code, note;       /* an address (mailto:); an inline code span the app follows; a footnote's reference (url its text) */
    int e0, e1;                  /* an edited view's: the link's bytes in the text; e1 0 not kept */
} md_link;
static inline bool md_ws(unsigned char c) { return c == 0 || c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

/* ---- what an edited view knows of its text (cui_markdown_opts.edit, cui_markdown_edit.c) ----
 * Offsets in the text as it is laid out: the app's, with an input method's composition put in at the caret. Text shown
 * from a copy (a paragraph of several lines joined, a code block's lines) keeps where each part of the copy came from. */
typedef struct { int at, src, end; } md_from;           /* from byte `at` of the copy: the text at src on; end >= 0: one unit that stands for [src, end) */
typedef struct { const char *p; int len; md_from *f; int n; } md_copy;
typedef struct { int node0, node1, b, e; int copy; bool weak; } md_part;   /* nodes that stand for [b, e) (a rule, a picture), or a code block of a copy (copy >= 0);
                                                                            * weak: only when no text of it was laid out */
typedef struct {
    bool on;
    int reveal;                  /* the marks there are shown; -1 none */
    int comp_at, comp_len;       /* the composition in the text; comp_len 0 none */
    md_copy *copy; int ncopy, copy_cap, last;
    md_part *part; int npart, part_cap;
    md_line pre, post;           /* the heading being built: its marks before and after the words, shown */
    bool post_line;              /* post is a line of its own (a setext heading's) */
    md_line open, close;         /* the code block being built: its fences' lines, shown (s NULL: none) */
    cui_color mark_c;
    struct md_block *block; int nblock, block_cap;   /* the tables and fenced code, to be asked about (cui_markdown_block_at) */
} md_edit_ctx;
/* one of them while it is built: its nodes [node0, node1), its bytes; a table's rows and header cells as nodes, and where
 * each cell's words begin (rows * cols; -1 a cell not written) */
typedef struct md_block { cui_md_block_kind kind; int node0, node1, b, e; bool open; int rows, cols, *row, *col, *cell; } md_block;

enum { TK_TXT, TK_DELIM, TK_CODE, TK_BR, TK_LOPEN, TK_LCLOSE, TK_AUTO, TK_TAG, TK_IMG };   /* TK_TAG, TK_IMG: HTML's */
typedef struct {
    const char *p; int len;
    uint8_t kind, ch, can_open, can_close, hidden, image;
    int16_t count, orig;
    int8_t pre[6], post[6];   /* strong, em, strike, and an HTML tag's code, sup, sub: closes before / opens after this token */
    int link;
    /* an edited view's: the element's bytes [e0, e1) (e1 0: none), its marks before and after the words, and what a token
     * whose words are not the text's own stands for (u1 0: they are) */
    int e0, e1, m0, m0n, m1, m1n, u0, u1;
    uint64_t seen;               /* TK_DELIM: which of its characters show as marks */
    int16_t shut;                /* and how many of them closed something, from its left */
} md_tok;

typedef struct { md_tok *t; int n, cap; } md_toks;
static inline md_tok *md_add(md_toks *T, int kind, const char *p, int len) {
    if (T->n >= T->cap) return NULL;
    md_tok *t = &T->t[T->n++];
    memset(t, 0, sizeof *t);
    t->kind = (uint8_t)kind; t->p = p; t->len = len; t->link = -1;
    return t;
}

/* ---- a view's build ---- */
typedef struct {
    cui_font reg, bold, mono;
    float size, mono_size, lh;   /* points, scaled */
    float pad;                   /* inline code: padding inside its tint */
} md_font;
enum { MS_STRONG = 1, MS_EM = 2, MS_STRIKE = 4, MS_CODE = 8, MS_BREAK = 16, MS_IMAGE = 32, MS_SUP = 64, MS_SUB = 128, MS_MARK = 256 };
/* MS_IMAGE: an app's picture, p its source; MS_MARK: a mark shown at the caret. iw, ih, tex: MS_IMAGE's. u0, u1: the bytes of the text
 * it stands for when p is not that text (u1 0: p is) */
typedef struct { const char *p; int len; uint16_t style; int link; float iw, ih; cui_texture tex; int u0, u1; } md_run;
typedef struct { md_run *runs; int nruns; md_link *links; int nlinks; } md_inline;
typedef struct { const char *p; int len; float x, w; int line, run, link; uint16_t style; uint8_t lead; float ih; cui_texture tex; int u0, u1; } md_seg;
typedef struct {
    const md_seg *seg; int n;
    md_font f;
    cui_color fg, link_c, code_bg, mark_c;
    const float *hover, *focus;   /* per link of the block */
    const md_link *links;
    bool underline_rest;          /* links keep a full underline (text on a colored surface) */
} md_paint;
typedef struct { int kind; int depth; cui_color c; const char *num; md_font f; } md_mark_paint;   /* kind 0 bullet, 1 number, 2 a task's box, 3 ticked */

/* a definition: "[label]: url" (a reference link's), "[^label]: text" (a footnote's) */
#define MD_MAX_DEFS 256      /* a view's definitions past this are not known: their links stay text */
typedef struct { const char *label; int llen; const char *url; int ulen; bool note; } md_def;

typedef struct {
    cui_ctx *ui;
    cui_id id;
    const char *src;
    int len, content_end;
    bool streaming, compact, fit, custom_color;
    float body;                  /* unscaled body size */
    float u;                     /* spacing unit: body / 13 */
    cui_color fg, fg2, link_c, code_bg, marker_c, rule_c, rail_c;
    int link_seq, code_seq, table_seq;
    int *blk_off, *blk_node, nblk;   /* the top-level blocks: first byte, first node (when asked, MD_MAX_BLOCKS) */
    cui_markdown_result *res;
    cui_code_spans_fn code_spans;
    void *code_spans_user;
    cui_code_block_fn code_block;
    void *code_block_user;
    cui_md_image_fn image;
    void *image_user;
    cui_md_inline_image_fn inline_image;
    void *inline_image_user;
    bool html;                   /* HTML's blocks and tags (cui_markdown_opts.html) */
    bool tags;                   /* HTML's style tags among words (cui_markdown_opts.inline_html) */
    bool table_grid;             /* .table_grid */
    bool tasks_fixed;            /* task boxes are drawn, not clicked (.tasks_read_only) */
    cui_md_code_link_fn code_link;
    void *code_link_user;
    md_def *defs; int ndefs;
    md_edit_ctx ed;
    long html_scan;              /* bytes left to look through for closing tags (MD_HTML_SCAN) */
} md_ctx;

/* align: its text's (HTML's align=); strong: its paragraphs bold (a <th>'s) */
typedef struct { float w; int depth; bool tight; cui_color fg; uint8_t align; bool strong; } md_box;

/* ---- HTML ---- */
#define MD_TAG_MAX 1024          /* bytes one tag may take; a longer one is text */
#define MD_HTML_SCAN (8 << 20)   /* bytes looked through for closing tags in one view; past it an element ends at its blank line */
#define MD_HTML_ROWS 256         /* a table's rows past this are not shown */

enum { HT_NONE, HT_HIDE, HT_B, HT_I, HT_S, HT_CODE, HT_SUP, HT_SUB, HT_A, HT_IMG, HT_BR, HT_BLOCK };   /* HT_B..HT_SUB: in pre/post's order */
typedef struct { char name[12]; uint8_t kind; bool close, self, comment; const char *attrs; int alen; } md_tag;
typedef struct { int li, col; } md_pos;                 /* a byte of a line list: its line, its byte in that line */

/* cui_markdown.c */
float cui__md_blocks(md_ctx *c, const md_line *L, int n, const md_box *b);
float cui__md_heading(md_ctx *c, const md_box *b, int level, const char *s, int len, bool tail);
float cui__md_inline_block(md_ctx *c, const char *s, int n, const md_font *f, cui_color fg, bool tail, float W, int align);
float cui__md_code(md_ctx *c, const md_line *L, int n, int strip, md_line lang);
const char *cui__md_join(md_ctx *c, const md_line *L, int n, int *out_len);
md_font cui__md_make_font(md_ctx *c, float size, cui_font reg, cui_font bold, float lh_mul);
md_font cui__md_body(md_ctx *c);
float cui__md_inline_emit(md_ctx *c, const md_inline *in, const md_font *f, cui_color fg, int align, float W);
const md_paint *cui__md_painted(const cui_node *n);   /* the words an inline block's node paints; NULL not one */
cui_font cui__md_font_of(const md_font *f, int style);
float cui__md_size_of(const md_font *f, int style);
void cui__md_paint_marker(cui_ctx *ui, cui_node *n, void *data);
void cui__md_paint_rail(cui_ctx *ui, cui_node *n, void *data);

/* cui_markdown_html.c */
int cui__md_tag_at(const char *s, int n, int i, md_tag *t, int *no_end);
void cui__md_inline_tag(md_toks *T, const md_tag *g, const char *at, md_link *links, int *nl, int cap, int *open, int *a);
bool cui__md_html_start(md_line T);
bool cui__md_html_shows(md_line T);
float cui__md_html_block(md_ctx *c, const md_box *b, const md_line *L, int n, int i, int col, md_pos *end);
bool cui__md_picture_box(md_ctx *c, const md_box *b, const char *src, int sl, const char *alt, int al, float max_w);
bool cui__md_html_picture(md_ctx *c, const md_box *b, const md_line *L, int n);
md_pos cui__md_html_extent(md_ctx *c, const md_line *L, int n, int i, int col);

/* cui_markdown_edit.c: an edited view (cui_markdown_opts.edit) */
const char *cui__md_edit_open(md_ctx *c, const char *text, int *len, const cui_md_edit *e);
void cui__md_edit_close(md_ctx *c, int root, const cui_md_edit *e);
md_from *cui__md_copy(md_ctx *c, const char *p, int len, int parts);
void cui__md_copied(md_ctx *c, int parts);
int cui__md_src(md_ctx *c, const char *p);
int cui__md_src_end(md_ctx *c, const char *p, int len);
int cui__md_reveal_in(md_ctx *c, const char *s, int n);
bool cui__md_on(const md_ctx *c, int b, int e);
bool cui__md_on_line(const md_ctx *c, md_line L);
int cui__md_part(md_ctx *c, int b, int e, int copy, bool weak);
void cui__md_part_end(md_ctx *c, int part);
md_block *cui__md_block_begin(md_ctx *c, cui_md_block_kind kind, int b, int e);   /* the nodes from here to node1 (set when it is built; the pointer holds until the next one begins) */
void cui__md_empty_line(md_ctx *c, md_line L, float lh);
void cui__md_raw_line(md_ctx *c, md_line L, float W);

#endif
