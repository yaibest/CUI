/* Markdown view: a CommonMark-ish subset rendered as native content.
 *
 * The text is parsed every frame straight from the caller's buffer. Blocks are
 * found line by line (containers strip their prefixes into new line lists that
 * still point into the text), inline styles come from a delimiter stack, and
 * each paragraph is wrapped by hand, since one line mixes fonts, into a single
 * painted node with an invisible hit box per link. Code blocks and tables are
 * drawn by cui_code_block and cui_table. Memory comes from the frame arena. */
#include "cui_markdown.h"


#define MD_MAX_DEPTH 12      /* containers nested deeper show as text */
#define MD_WINDOW 64         /* how far back a closing * or _ looks for its opener */
#define MD_MAX_RUN 64        /* longer runs of * _ ~ are plain text */
#define MD_MAX_TICKS 32      /* longer runs of backticks are plain text */
#define MD_SHEAR 0.2f        /* slant of the synthesized italic (about 11 degrees) */

/* ------------------------------------------------------------------------ */
/* Lines                                                                    */
/* ------------------------------------------------------------------------ */

/* ------------------------------------------------------------------------ */
/* Inline parsing                                                           */
/* ------------------------------------------------------------------------ */

static bool md_punct(unsigned char c) { return (c >= 33 && c <= 47) || (c >= 58 && c <= 64) || (c >= 91 && c <= 96) || (c >= 123 && c <= 126); }
/* what a bare URL may follow: a space, an opening mark, or a character of a script written without spaces (every
 * byte past ASCII): "访问https://a.b" is a link, "xhttps://a.b" is not */
static bool md_url_lead(unsigned char c) { return md_ws(c) || c >= 0x80 || strchr("(*_~\"'[{<>:;,=|", c) != NULL; }

/* the character that ends at s[i], and the one that starts there; 0 past the ends */
static uint32_t md_cp_before(const char *s, int i) {
    if (i <= 0) return 0;
    int a = cui__utf8_prev(s, i);
    uint32_t cp = 0;
    cui__utf8_decode(s + a, i - a, &cp);
    return cp;
}
static uint32_t md_cp_at(const char *s, int n, int i) {
    uint32_t cp = 0;
    if (i < n) cui__utf8_decode(s + i, n - i, &cp);
    return cp;
}

/* the marks of ordinary writing past ASCII: dashes, quotes, the ellipsis */
static bool md_wide_punct(uint32_t cp) { return cp >= 0x2010 && cp <= 0x205E; }

/* outside an emphasis marker: what lets it open or close beside a punctuation mark. CommonMark asks for a space or a
 * mark; Chinese, Japanese and Korean have no spaces, so their characters do as well ("**foo()**是") */
static bool md_flank(uint32_t cp) { return cp < 0x80 ? md_ws((unsigned char)cp) || md_punct((unsigned char)cp) : md_wide_punct(cp) || cui__cjk_char(cp); }

/* (destination "title") after a ]. Returns 1 and the end, 0 when it is not a
 * link, -1 when the text ends first. */
static int md_link_dest(const char *s, int n, int at, const char **url, int *ulen, int *end) {
    if (at >= n) return -1;
    if (s[at] != '(') return 0;
    int j = at + 1;
    while (j < n && md_ws((unsigned char)s[j])) j++;
    if (j >= n) return -1;
    int us = j, ue;
    if (s[j] == '<') {
        us = ++j;
        while (j < n && s[j] != '>' && s[j] != '\n') { if (s[j] == '\\' && j + 1 < n) j++; j++; }
        if (j >= n) return -1;
        if (s[j] != '>') return 0;
        ue = j++;
    } else {
        int depth = 0;
        while (j < n && !md_ws((unsigned char)s[j])) {
            if (s[j] == '\\' && j + 1 < n) { j += 2; continue; }
            if (s[j] == '(') { if (++depth > 32) return 0; }
            else if (s[j] == ')') { if (depth == 0) break; depth--; }
            j++;
        }
        if (j >= n) return -1;
        ue = j;
    }
    while (j < n && md_ws((unsigned char)s[j])) j++;
    if (j >= n) return -1;
    if (s[j] == '"' || s[j] == '\'' || s[j] == '(') {
        char q = s[j] == '(' ? ')' : s[j];
        j++;
        while (j < n && s[j] != q) { if (s[j] == '\\' && j + 1 < n) j++; j++; }
        if (j >= n) return -1;
        j++;
        while (j < n && md_ws((unsigned char)s[j])) j++;
        if (j >= n) return -1;
    }
    if (s[j] != ')') return 0;
    *url = s + us; *ulen = ue - us; *end = j + 1;
    return 1;
}

/* <scheme:...> autolink: index of the closing >, or -1 */
static int md_autolink(const char *s, int n, int i) {
    int j = i + 1, k = 0;
    if (j >= n || !((s[j] >= 'a' && s[j] <= 'z') || (s[j] >= 'A' && s[j] <= 'Z'))) return -1;
    while (j < n && k < 32 && ((s[j] >= 'a' && s[j] <= 'z') || (s[j] >= 'A' && s[j] <= 'Z') || (s[j] >= '0' && s[j] <= '9') ||
                               s[j] == '+' || s[j] == '.' || s[j] == '-')) { j++; k++; }
    if (k < 2 || j >= n || s[j] != ':') return -1;
    while (j < n && s[j] != '>' && s[j] != '<' && !md_ws((unsigned char)s[j])) j++;
    return j < n && s[j] == '>' ? j : -1;
}

/* <name@host.tld>: index of the closing >, or -1 */
static int md_automail(const char *s, int n, int i) {
    int at = -1, dot = -1, j = i + 1;
    for (; j < n && j - i < 256 && s[j] != '>'; j++) {
        unsigned char c = (unsigned char)s[j];
        if (c == '@') { if (at >= 0 || j == i + 1) return -1; at = j; continue; }
        if (c == '.' && at >= 0) dot = j;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_' || c == '+')) return -1;
    }
    return j < n && s[j] == '>' && at >= 0 && dot > at + 1 && dot < j - 1 ? j : -1;
}

/* "&name;", "&#8212;" or "&#x2014;" at s[i]: the bytes it takes, its characters in out (NUL ended); 0 not one */
static int md_entity(const char *s, int n, int i, char out[8]) {
    static const struct { const char *name, *is; } ent[] = {
        { "amp", "&" }, { "lt", "<" }, { "gt", ">" }, { "quot", "\"" }, { "apos", "'" }, { "nbsp", "\xc2\xa0" },
        { "copy", "\xc2\xa9" }, { "reg", "\xc2\xae" }, { "trade", "\xe2\x84\xa2" }, { "deg", "\xc2\xb0" }, { "sect", "\xc2\xa7" },
        { "para", "\xc2\xb6" }, { "middot", "\xc2\xb7" }, { "bull", "\xe2\x80\xa2" }, { "hellip", "\xe2\x80\xa6" },
        { "ndash", "\xe2\x80\x93" }, { "mdash", "\xe2\x80\x94" }, { "lsquo", "\xe2\x80\x98" }, { "rsquo", "\xe2\x80\x99" },
        { "ldquo", "\xe2\x80\x9c" }, { "rdquo", "\xe2\x80\x9d" }, { "laquo", "\xc2\xab" }, { "raquo", "\xc2\xbb" },
        { "times", "\xc3\x97" }, { "divide", "\xc3\xb7" }, { "plusmn", "\xc2\xb1" }, { "micro", "\xc2\xb5" }, { "ne", "\xe2\x89\xa0" },
        { "le", "\xe2\x89\xa4" }, { "ge", "\xe2\x89\xa5" }, { "asymp", "\xe2\x89\x88" }, { "infin", "\xe2\x88\x9e" },
        { "larr", "\xe2\x86\x90" }, { "uarr", "\xe2\x86\x91" }, { "rarr", "\xe2\x86\x92" }, { "darr", "\xe2\x86\x93" },
        { "harr", "\xe2\x86\x94" }, { "check", "\xe2\x9c\x93" }, { "cent", "\xc2\xa2" }, { "pound", "\xc2\xa3" }, { "yen", "\xc2\xa5" },
        { "euro", "\xe2\x82\xac" }, { "ensp", " " }, { "emsp", " " }, { "thinsp", " " },
    };
    int j = i + 1;
    if (j < n && s[j] == '#') {
        bool hex = ++j < n && (s[j] == 'x' || s[j] == 'X');
        if (hex) j++;
        uint32_t cp = 0;
        int d0 = j;
        for (; j < n && j - d0 < 7; j++) {
            int ch = cui__ascii_lower(s[j]), v = ch >= '0' && ch <= '9' ? ch - '0' : hex && ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
            if (v < 0) break;
            cp = cp * (hex ? 16u : 10u) + (uint32_t)v;
        }
        if (j == d0 || j >= n || s[j] != ';') return 0;
        if (cp < 32 || cp == 127 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        out[cui__utf8_encode(cp, out)] = 0;
        return j + 1 - i;
    }
    int k0 = j;
    while (j < n && j - k0 < 8 && s[j] >= 'a' && s[j] <= 'z') j++;
    if (j == k0 || j >= n || s[j] != ';') return 0;
    for (int k = 0; k < CUI_COUNTOF(ent); k++)
        if ((int)strlen(ent[k].name) == j - k0 && !strncmp(ent[k].name, s + k0, (size_t)(j - k0))) { memcpy(out, ent[k].is, strlen(ent[k].is) + 1); return j + 1 - i; }
    return 0;
}

/* ---- definitions ---- */

/* labels are the same whatever their case (ASCII's) and however wide their spaces */
static bool md_label_eq(const char *a, int an, const char *b, int bn) {
    int i = 0, j = 0;
    while (i < an && md_ws((unsigned char)a[i])) i++;
    while (j < bn && md_ws((unsigned char)b[j])) j++;
    while (an > i && md_ws((unsigned char)a[an - 1])) an--;
    while (bn > j && md_ws((unsigned char)b[bn - 1])) bn--;
    while (i < an && j < bn) {
        bool sa = md_ws((unsigned char)a[i]), sb = md_ws((unsigned char)b[j]);
        if (sa != sb) return false;
        if (sa) {
            while (i < an && md_ws((unsigned char)a[i])) i++;
            while (j < bn && md_ws((unsigned char)b[j])) j++;
            continue;
        }
        if (cui__ascii_lower(a[i]) != cui__ascii_lower(b[j])) return false;
        i++; j++;
    }
    return i == an && j == bn;
}

static const md_def *md_find_def(const md_ctx *c, const char *label, int n, bool note) {
    if (n <= 0) return NULL;
    for (int k = 0; k < c->ndefs; k++)
        if (c->defs[k].note == note && md_label_eq(c->defs[k].label, c->defs[k].llen, label, n)) return &c->defs[k];
    return NULL;
}

/* T (its indent gone) is a definition on its one line. A link's destination has to look like one (a '/', '.', '#' or
 * ':' in it, or <>): "[note]: word" in an answer is words, not a definition to hide */
static bool md_def_line(md_line T, md_def *d) {
    if (T.len < 4 || T.s[0] != '[') return false;
    int j = 1;
    while (j < T.len && T.s[j] != ']') { if (T.s[j] == '[') return false; j += T.s[j] == '\\' ? 2 : 1; }
    if (j + 1 >= T.len || T.s[j + 1] != ':') return false;
    memset(d, 0, sizeof *d);
    d->note = T.s[1] == '^';
    d->label = T.s + 1 + d->note;
    d->llen = j - 1 - d->note;
    if (md_blank((md_line){ d->label, d->llen, 0 })) return false;
    md_line R = md_trim(md_skip(T, j + 2));
    if (d->note) { d->url = R.s; d->ulen = R.len; return true; }
    int e = 0;
    if (R.len > 1 && R.s[0] == '<') {
        while (e < R.len && R.s[e] != '>') e++;
        if (e >= R.len) return false;
        d->url = R.s + 1; d->ulen = e - 1;
        e++;
    } else {
        bool looks = false;
        while (e < R.len && !md_sp(R.s[e])) { looks |= strchr("/.#:", R.s[e]) != NULL; e++; }
        if (!looks) return false;
        d->url = R.s; d->ulen = e;
    }
    md_line Q = md_trim(md_skip(R, e));   /* a title, or nothing */
    if (Q.len && !(Q.len > 1 && ((Q.s[0] == '"' && Q.s[Q.len - 1] == '"') || (Q.s[0] == '\'' && Q.s[Q.len - 1] == '\'') || (Q.s[0] == '(' && Q.s[Q.len - 1] == ')')))) return false;
    return d->ulen > 0;
}

/* <br>, <br/>, <br />: end of the tag, or -1 */
static int md_br_tag(const char *s, int n, int i) {
    if (i + 3 >= n || (s[i + 1] != 'b' && s[i + 1] != 'B') || (s[i + 2] != 'r' && s[i + 2] != 'R')) return -1;
    int j = i + 3;
    while (j < n && s[j] == ' ') j++;
    if (j < n && s[j] == '/') j++;
    return j < n && s[j] == '>' ? j + 1 : -1;
}

/* bare https://, http:// and www. links: end of the URL, or i */
static int md_bare_url(const char *s, int n, int i, bool *www) {
    int pre = 0;
    if (n - i > 8 && !strncmp(s + i, "https://", 8)) pre = 8;
    else if (n - i > 7 && !strncmp(s + i, "http://", 7)) pre = 7;
    else if (n - i > 4 && !strncmp(s + i, "www.", 4)) { pre = 4; *www = true; }
    if (!pre) return i;
    int e = i + pre;
    while (e < n && !md_ws((unsigned char)s[e]) && s[e] != '<') {   /* to a space, or the Chinese that goes on after it */
        if ((unsigned char)s[e] >= 0x80) {
            uint32_t cp = md_cp_at(s, n, e);
            if (md_wide_punct(cp) || cui__cjk_char(cp)) break;
            e = cui__utf8_next(s, n, e);
        } else e++;
    }
    while (e > i + pre && strchr("?!.,:*_~'\";", s[e - 1])) e--;
    if (e > i + pre && s[e - 1] == ')') {
        int open = 0, close = 0;
        for (int k = i; k < e; k++) { if (s[k] == '(') open++; else if (s[k] == ')') close++; }
        if (close > open) e--;
    }
    return e > i + pre ? e : i;
}

static void md_emit(md_run *runs, int *nr, const char *p, int len, int style, int link) {
    if (len <= 0 && !(style & MS_BREAK)) return;
    if (*nr > 0 && !(style & MS_BREAK)) {
        md_run *q = &runs[*nr - 1];
        if (q->style == style && q->link == link && q->p + q->len == p && !q->u1) { q->len += len; return; }
    }
    md_run *r = &runs[(*nr)++];
    r->p = p; r->len = len; r->style = (uint16_t)style; r->link = link;
    r->iw = r->ih = 0; r->tex = 0; r->u0 = r->u1 = 0;
}

/* .inline_html: whether a tag among words styles them: <b>, <i>, <s>, <code>, <kbd>, <sup>, <sub> and their like, with
 * their closing tag ahead ("the <b> tag" stays words) or, closing, one of them open. s[at]: the byte after the tag */
static bool md_style_tag(const md_tag *g, const char *s, int n, int at, bool tail, const int *open, bool *no_close) {
    int q = g->kind - HT_B, l = (int)strlen(g->name);
    if (g->comment || g->self || g->kind < HT_B || g->kind > HT_SUB) return false;
    if (g->close) return open[q] > 0;
    if (tail) return true;
    if (no_close[q]) return false;
    for (int k = at; k + l + 2 < n; k++) {
        if (s[k] != '<' || s[k + 1] != '/' || s[k + 2 + l] != '>') continue;
        int j = 0;
        while (j < l && cui__ascii_lower(s[k + 2 + j]) == g->name[j]) j++;
        if (j == l) return true;
    }
    no_close[q] = true;
    return false;
}

/* Parses inline markdown into styled runs. tail: the text is still arriving
 * and this is its end, so unclosed markers render as if closed. */
static md_inline md_parse_inline(md_ctx *c0, const char *s, int n, bool tail) {
    cui_ctx *ui = c0->ui;
    md_inline out;
    memset(&out, 0, sizeof out);
    if (n <= 0) return out;
    int specials = 0;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c == '*' || c == '_' || c == '~' || c == '`' || c == '[' || c == ']' || c == '!' || c == '\\' || c == '<' || c == '&' || c == '\n') specials++;
        else if ((c == 'h' || c == 'w') && (i == 0 || md_url_lead((unsigned char)s[i - 1]))) specials++;
    }
    md_toks T;
    T.cap = specials * 2 + 2; T.n = 0;
    T.t = cui__frame_alloc(ui, sizeof(md_tok) * (size_t)T.cap);
    int link_cap = specials + 1, nl = 0;
    md_link *links = cui__frame_alloc(ui, sizeof(md_link) * (size_t)link_cap);
    int stack[32], nb = 0;            /* open [ and ![ tokens */
    int no_tick[MD_MAX_TICKS + 1];    /* no closing run of this length at or after */
    for (int k = 0; k <= MD_MAX_TICKS; k++) no_tick[k] = n + 1;
    int tag_open[6] = { 0, 0, 0, 0, 0, 0 }, tag_a = -1, no_cmt = n + 1;   /* HTML's: open <b> <i> <s> <code> <sup> <sub>, the open <a> */
    bool no_close[6] = { false, false, false, false, false, false };       /* (.inline_html) no closing tag of this kind ahead */
    int i = 0, ts = 0;
    const int rv = c0->ed.on ? cui__md_reveal_in(c0, s, n) : -1;   /* the caret whose element shows its marks */
    int tag_at[6] = { 0 }, tag_a_at = 0;   /* the open tags' tokens */
#define MD_ELEM(t, a, b, x, xn, y, yn) do { if (t) { (t)->e0 = (a); (t)->e1 = (b); (t)->m0 = (x); (t)->m0n = (xn); (t)->m1 = (y); (t)->m1n = (yn); } } while (0)
#define MD_FLUSH() do { if (i > ts) md_add(&T, TK_TXT, s + ts, i - ts); } while (0)
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\\' && i + 1 < n && md_punct((unsigned char)s[i + 1])) {
            MD_FLUSH();
            md_tok *t = md_add(&T, TK_TXT, s + i + 1, 1);
            MD_ELEM(t, i, i + 2, i, 1, 0, 0);
            i += 2; ts = i;
            continue;
        }
        if (c == '\n') { MD_FLUSH(); md_add(&T, TK_BR, s + i, 0); i++; ts = i; continue; }
        if (c == '`') {
            int k = 0;
            while (i + k < n && s[i + k] == '`') k++;
            MD_FLUSH();
            int close = -1;
            if (k <= MD_MAX_TICKS && i + k < no_tick[k]) {
                int j = i + k;
                while (j < n) {
                    if (s[j] != '`') { j++; continue; }
                    int m = j;
                    while (m < n && s[m] == '`') m++;
                    if (m - j == k) { close = j; break; }
                    j = m;
                }
                if (close < 0) no_tick[k] = i + k;
            }
            int cs = i + k, ce = close >= 0 ? close : n;
            if (close >= 0 || (tail && k <= MD_MAX_TICKS)) {
                bool all_sp = true;
                for (int q = cs; q < ce; q++) if (s[q] != ' ') { all_sp = false; break; }
                if (close >= 0 && ce - cs >= 2 && s[cs] == ' ' && s[ce - 1] == ' ' && !all_sp) { cs++; ce--; }
                md_tok *t = md_add(&T, TK_CODE, s + cs, ce - cs);
                if (t && close >= 0 && c0->code_link && nl < link_cap && ce > cs && c0->code_link(ui, c0->code_link_user, s + cs, ce - cs)) {
                    links[nl] = (md_link){ .url = s + cs, .len = ce - cs, .autolink = true, .code = true };
                    t->link = nl++;
                }
                MD_ELEM(t, i, close >= 0 ? close + k : n, i, cs - i, ce, close >= 0 ? close + k - ce : 0);
                i = close >= 0 ? close + k : n;
            } else {
                md_add(&T, TK_TXT, s + i, k);
                i += k;
            }
            ts = i;
            continue;
        }
        if (c == '*' || c == '_' || c == '~') {
            int k = 0;
            while (i + k < n && s[i + k] == (char)c) k++;
            MD_FLUSH();
            md_tok *t = md_add(&T, TK_DELIM, s + i, k);
            if (t) {
                unsigned char before = i > 0 ? (unsigned char)s[i - 1] : 0, after = i + k < n ? (unsigned char)s[i + k] : 0;
                bool lf = !md_ws(after) && (!md_punct(after) || md_ws(before) || md_punct(before));
                bool rf = !md_ws(before) && (!md_punct(before) || md_ws(after) || md_punct(after));
                t->ch = c;
                t->count = t->orig = (int16_t)CUI_MIN(k, 127);
                if (c == '_') { t->can_open = lf && (!rf || md_punct(before)); t->can_close = rf && (!lf || md_punct(after)); }
                else {
                    t->can_open = !md_ws(after) && (!md_punct(after) || md_flank(md_cp_before(s, i)));
                    t->can_close = !md_ws(before) && (!md_punct(before) || md_flank(md_cp_at(s, n, i + k)));
                }
                if (k > MD_MAX_RUN || (c == '~' && k != 2)) t->can_open = t->can_close = 0;
                if (tail && i + k >= n) { t->hidden = 1; t->can_open = t->can_close = 0; }   /* may still grow */
            }
            i += k; ts = i;
            continue;
        }
        if (c == '[' && c0->ndefs && i + 2 < n && s[i + 1] == '^') {   /* a footnote's reference: its label, raised */
            int j = i + 2;
            while (j < n && j - i < 64 && s[j] != ']' && s[j] != '[' && s[j] != '\n') j++;
            const md_def *d = j < n && s[j] == ']' && nl < link_cap ? md_find_def(c0, s + i + 2, j - i - 2, true) : NULL;
            if (d) {
                MD_FLUSH();
                md_tok *t = md_add(&T, TK_AUTO, s + i + 2, j - i - 2);
                if (t) {
                    links[nl] = (md_link){ .url = d->url, .len = d->ulen, .note = true };
                    t->link = nl++;
                    MD_ELEM(t, i, j + 1, i, 2, j, 1);
                }
                i = j + 1; ts = i;
                continue;
            }
        }
        if (c == '[' || (c == '!' && i + 1 < n && s[i + 1] == '[')) {
            int k = c == '!' ? 2 : 1;
            MD_FLUSH();
            md_tok *t = md_add(&T, TK_LOPEN, s + i, k);
            if (t) {
                t->image = c == '!';
                if (nb < 32) stack[nb++] = T.n - 1;
                else t->kind = TK_TXT;
            }
            i += k; ts = i;
            continue;
        }
        if (c == ']') {
            MD_FLUSH();
            const char *url = NULL;
            int ulen = 0, end = i + 1;
            int st = md_link_dest(s, n, i + 1, &url, &ulen, &end);
            int ob = nb > 0 ? stack[nb - 1] : -1;
            bool pending = tail && st < 0;
            if (ob >= 0 && st != 1 && c0->ndefs) {   /* [text][label], [label][] or [label]: a definition's */
                const char *lab = T.t[ob].p + T.t[ob].len;
                int ll = (int)(s + i - lab), e = i + 1;
                if (i + 1 < n && s[i + 1] == '[') {
                    int j = i + 2;
                    while (j < n && s[j] != ']' && s[j] != '[') j++;
                    if (j < n && s[j] == ']') {
                        if (j > i + 2) { lab = s + i + 2; ll = j - i - 2; }
                        e = j + 1;
                    }
                }
                const md_def *d = md_find_def(c0, lab, ll, false);
                if (d) { url = d->url; ulen = d->ulen; end = e; st = 1; pending = false; }
            }
            if (ob >= 0 && nl < link_cap && (st == 1 || pending)) {
                md_link *L = &links[nl];
                *L = (md_link){ .url = url, .len = ulen }; L->pending = st != 1; L->image = T.t[ob].image;
                T.t[ob].link = nl;
                md_tok *t = md_add(&T, TK_LCLOSE, s + i, 0);
                if (t) t->link = nl;
                if (st == 1 && c0->ed.on) {
                    md_tok *o = &T.t[ob];
                    int from = (int)(o->p - s);
                    MD_ELEM(o, from, end, from, o->len, 0, 0);
                    MD_ELEM(t, from, end, i, end - i, 0, 0);
                    L->e0 = cui__md_src(c0, s + from);
                    L->e1 = cui__md_src_end(c0, s + from, end - from);
                }
                nl++;
                bool image = T.t[ob].image;
                nb--;
                if (!image) {   /* links do not nest: earlier [ become text */
                    int keep = 0;
                    for (int q = 0; q < nb; q++) if (T.t[stack[q]].image) stack[keep++] = stack[q];
                    nb = keep;
                }
                i = st == 1 ? end : n;
            } else {
                if (ob >= 0) nb--;
                md_add(&T, TK_TXT, s + i, 1);
                i++;
            }
            ts = i;
            continue;
        }
        if (c == '<') {
            int e = md_br_tag(s, n, i);
            if (e > 0) {
                MD_FLUSH();
                md_tok *t = md_add(&T, TK_BR, s + i, 0);
                MD_ELEM(t, i, e, i, e - i, 0, 0);
                i = e; ts = i;
                continue;
            }
            e = md_autolink(s, n, i);
            bool mail = e < 0 && (e = md_automail(s, n, i)) > 0;
            if (e > 0 && nl < link_cap) {
                MD_FLUSH();
                md_tok *t = md_add(&T, TK_AUTO, s + i + 1, e - i - 1);
                if (t) {
                    links[nl] = (md_link){ .url = s + i + 1, .len = e - i - 1, .autolink = true, .mail = mail };
                    t->link = nl++;
                    MD_ELEM(t, i, e + 1, i, 1, e, 1);
                }
                i = e + 1; ts = i;
                continue;
            }
            md_tag tg;
            if ((c0->html || c0->tags) && (e = cui__md_tag_at(s, n, i, &tg, &no_cmt)) > 0 && (c0->html || md_style_tag(&tg, s, n, e, tail, tag_open, no_close))) {
                MD_FLUSH();
                int before = T.n, a_was = tag_a;
                cui__md_inline_tag(&T, &tg, s + i, links, &nl, link_cap, tag_open, &tag_a);
                if (c0->ed.on) {
                    md_tok *t = T.n > before ? &T.t[T.n - 1] : md_add(&T, TK_TAG, s + i, 0);   /* (one that shows nothing: its text when the caret is on it) */
                    MD_ELEM(t, i, e, i, e - i, 0, 0);
                    if (t && t->kind == TK_IMG) {
                        t->u0 = i; t->u1 = e;
                        links[t->link].e0 = cui__md_src(c0, s + i);
                        links[t->link].e1 = cui__md_src_end(c0, s + i, e - i);
                    }
                    int q = tg.kind - HT_B, *open = tg.kind >= HT_B && tg.kind <= HT_SUB ? &tag_at[q] : tg.kind == HT_A ? &tag_a_at : NULL;
                    if (t && open && T.n > before) {   /* a pair: both show when the caret is in it */
                        if (!tg.close) *open = T.n - 1;
                        else if (tg.kind != HT_A || a_was >= 0) { T.t[*open].e1 = e; t->e0 = T.t[*open].e0; }
                    }
                }
                i = e; ts = i;
                continue;
            }
        }
        if (c == '&') {
            char is[8];
            int el = md_entity(s, n, i, is);
            if (el > 0) {
                MD_FLUSH();
                md_tok *t = md_add(&T, TK_TXT, cui__frame_strdup(ui, is, -1), (int)strlen(is));
                MD_ELEM(t, i, i + el, 0, 0, 0, 0);
                if (t) { t->u0 = i; t->u1 = i + el; }
                i += el; ts = i;
                continue;
            }
        }
        if ((c == 'h' || c == 'w') && (i == 0 || md_url_lead((unsigned char)s[i - 1]))) {
            bool www = false;
            int e = md_bare_url(s, n, i, &www);
            if (e > i && nl < link_cap) {
                MD_FLUSH();
                md_tok *t = md_add(&T, TK_AUTO, s + i, e - i);
                if (t) {
                    links[nl] = (md_link){ .url = s + i, .len = e - i, .www = www, .autolink = true };
                    t->link = nl++;
                }
                i = e; ts = i;
                continue;
            }
        }
        i++;
    }
    MD_FLUSH();
#undef MD_FLUSH
#undef MD_ELEM
    /* an unclosed [ at the end may still become a link: hold it back */
    if (tail) for (int q = 0; q < nb; q++) T.t[stack[q]].hidden = 1;

    /* emphasis: each closer looks back for the nearest opener of its kind */
    int *dl = cui__frame_alloc(ui, sizeof(int) * (size_t)(T.n + 1)), nd = 0;
    for (int k = 0; k < T.n; k++) if (T.t[k].kind == TK_DELIM && (T.t[k].can_open || T.t[k].can_close)) dl[nd++] = k;
    for (int ci = 0; ci < nd; ci++) {
        md_tok *C = &T.t[dl[ci]];
        if (!C->can_close) continue;
        while (C->count > 0) {
            int found = -1;
            for (int oi = ci - 1; oi >= 0 && ci - oi <= MD_WINDOW; oi--) {
                md_tok *O = &T.t[dl[oi]];
                if (O->ch != C->ch || !O->can_open || O->count <= 0) continue;
                if (C->ch == '~') { if (O->count < 2 || C->count < 2) continue; }
                else if ((O->can_close || C->can_open) && (O->orig + C->orig) % 3 == 0 && !(O->orig % 3 == 0 && C->orig % 3 == 0)) continue;
                found = oi;
                break;
            }
            if (found < 0) break;
            md_tok *O = &T.t[dl[found]];
            int use = C->ch == '~' ? 2 : (O->count >= 2 && C->count >= 2 ? 2 : 1);
            int st = C->ch == '~' ? 2 : (use == 2 ? 0 : 1);
            O->post[st]++; C->pre[st]++;
            if (rv >= 0) {   /* its marks: the opener's from its inside end, the closer's from its left */
                int oa = (int)(O->p - s) + O->shut + O->count - use, ca = (int)(C->p - s) + C->shut;
                if (rv >= oa && rv <= ca + use) {
                    for (int q = 0; q < use; q++) {
                        O->seen |= 1ull << ((oa - (int)(O->p - s) + q) & 63);
                        C->seen |= 1ull << ((C->shut + q) & 63);
                    }
                }
            }
            C->shut = (int16_t)(C->shut + use);
            O->count = (int16_t)(O->count - use); C->count = (int16_t)(C->count - use);
            for (int k = found + 1; k < ci; k++) T.t[dl[k]].can_open = T.t[dl[k]].can_close = 0;
        }
    }
    if (tail) {   /* openers still waiting for their closer style the rest of the text */
        for (int k = 0; k < nd; k++) {
            md_tok *O = &T.t[dl[k]];
            if (!O->can_open || O->count <= 0) continue;
            if (O->ch == '~') { if (O->count >= 2) O->post[2]++; }
            else { if (O->count >= 2) O->post[0]++; if (O->count % 2 == 1) O->post[1]++; }
            O->count = 0;
        }
    }

    /* runs */
    md_run *runs = cui__frame_alloc(ui, sizeof(md_run) * (size_t)(T.n * (rv >= 0 ? 6 : 3) + 1));
    int nr = 0, cnt[6] = { 0, 0, 0, 0, 0, 0 }, cur = -1;
    for (int k = 0; k < T.n; k++) {
        md_tok *t = &T.t[k];
        for (int q = 0; q < 6; q++) cnt[q] -= t->pre[q];
        int style = (cnt[0] > 0 ? MS_STRONG : 0) | (cnt[1] > 0 ? MS_EM : 0) | (cnt[2] > 0 ? MS_STRIKE : 0) | (cnt[3] > 0 ? MS_CODE : 0) |
                    (cnt[4] > 0 ? MS_SUP : cnt[5] > 0 ? MS_SUB : 0);
        bool show = rv >= 0 && t->e1 > 0 && rv >= t->e0 && rv <= t->e1;
        if (show && t->u1) {   /* what it was written as, in place of what it stands for */
            md_emit(runs, &nr, s + t->u0, t->u1 - t->u0, MS_MARK, -1);
            for (int q = 0; q < 6; q++) cnt[q] += t->post[q];
            continue;
        }
        if (show && t->m0n) md_emit(runs, &nr, s + t->m0, t->m0n, MS_MARK, -1);
        switch (t->kind) {
        case TK_TXT: md_emit(runs, &nr, t->p, t->len, style, cur); break;
        case TK_DELIM:
            if (t->hidden) break;
            for (int a = 0; t->seen && a < t->shut; a++) if (t->seen >> (a & 63) & 1) md_emit(runs, &nr, t->p + a, 1, MS_MARK, -1);
            if (t->count > 0) md_emit(runs, &nr, t->p + t->shut, t->count, style, cur);
            for (int a = t->shut + t->count; t->seen && a < t->orig; a++) if (t->seen >> (a & 63) & 1) md_emit(runs, &nr, t->p + a, 1, MS_MARK, -1);
            break;
        case TK_CODE: md_emit(runs, &nr, t->p, t->len, style | MS_CODE, cur >= 0 ? cur : t->link); break;
        case TK_BR: md_emit(runs, &nr, t->p, 0, MS_BREAK, -1); break;
        case TK_LOPEN:
            if (t->link >= 0) cur = t->link;
            else if (!t->hidden) md_emit(runs, &nr, t->p, t->len, style, cur);
            break;
        case TK_LCLOSE: cur = -1; break;
        case TK_AUTO: md_emit(runs, &nr, t->p, t->len, style | (t->link >= 0 && links[t->link].note ? MS_SUP : 0), cur >= 0 ? cur : t->link); break;
        case TK_IMG: md_emit(runs, &nr, t->p, t->len, style, t->link); break;   /* (its picture's link, inside an <a> too) */
        default: break;
        }
        if (t->u1 && nr) {   /* (just added: its own words are not the text's) */
            runs[nr - 1].u0 = cui__md_src(c0, s + t->u0);
            runs[nr - 1].u1 = cui__md_src_end(c0, s + t->u0, t->u1 - t->u0);
        }
        if (show && t->m1n) md_emit(runs, &nr, s + t->m1, t->m1n, MS_MARK, -1);
        for (int q = 0; q < 6; q++) cnt[q] += t->post[q];
    }
    out.runs = runs; out.nruns = nr; out.links = links; out.nlinks = nl;
    return out;
}

/* ------------------------------------------------------------------------ */
/* Inline layout                                                            */
/* ------------------------------------------------------------------------ */

typedef struct { md_seg *seg; int n, cap; int lines; float widest; } md_lay;

cui_font cui__md_font_of(const md_font *f, int style) { return (style & MS_CODE) ? f->mono : (style & MS_STRONG) ? f->bold : f->reg; }
float cui__md_size_of(const md_font *f, int style) { return ((style & MS_CODE) ? f->mono_size : f->size) * ((style & (MS_SUP | MS_SUB)) ? 0.75f : 1.0f); }
static bool md_space_char(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

static float md_piece_w(cui_ctx *ui, const md_font *f, const md_run *R, int b, int e) {
    if (R->style & MS_IMAGE) return R->iw;
    float w = cui__text_width(ui, cui__md_font_of(f, R->style), cui__md_size_of(f, R->style), R->p + b, e - b, false);
    if (R->style & MS_CODE) { if (b == 0) w += f->pad; if (e == R->len) w += f->pad; }
    return w;
}

/* One line width per hard break, nothing wrapped: the natural width. */
static float md_runs_width(cui_ctx *ui, const md_inline *in, const md_font *f) {
    float w = 0, best = 0;
    for (int k = 0; k < in->nruns; k++) {
        const md_run *R = &in->runs[k];
        if (R->style & MS_BREAK) { best = CUI_MAX(best, w); w = 0; continue; }
        w += md_piece_w(ui, f, R, 0, R->len);
    }
    return CUI_MAX(best, w);
}

static md_seg *md_seg_add(cui_ctx *ui, md_lay *L, const md_inline *in, int run, const char *p, int len, float x, float w) {
    const md_run *R = &in->runs[run];
    if (L->n > 0) {
        md_seg *q = &L->seg[L->n - 1];
        if (q->line == L->lines && q->run == run && q->p + q->len == p && !q->u1) { q->len += len; q->w = x + w - q->x; return q; }
    }
    if (L->n == L->cap) {
        int ncap = L->cap ? L->cap * 2 : 32;
        md_seg *ns = cui__frame_alloc(ui, sizeof(md_seg) * (size_t)ncap);
        if (L->n) memcpy(ns, L->seg, sizeof(md_seg) * (size_t)L->n);
        L->seg = ns; L->cap = ncap;
    }
    md_seg *s = &L->seg[L->n++];
    s->p = p; s->len = len; s->x = x; s->w = w; s->line = L->lines; s->run = run; s->link = R->link;
    s->style = R->style; s->lead = (R->style & MS_CODE) && p == R->p;
    s->ih = R->ih; s->tex = R->tex;
    s->u0 = R->u0; s->u1 = R->u1;
    return s;
}

/* the end of the word that starts at b in R: a picture is one word */
static int md_word_end(const md_run *R, int b) {
    if (R->style & MS_IMAGE) return R->len;
    while (b < R->len && !md_space_char(R->p[b])) b++;
    return b;
}

/* From the character at byte b of run r, the end of the piece a line can not break: the next space, or a place between
 * two characters of which one is Chinese, Japanese or Korean (cui__cjk_break), whatever runs they are in: "**词**，"
 * keeps its comma. A picture counts as such a character. True when more of the word follows it. */
static bool md_piece_end(const md_inline *in, int r, int b, int *er, int *eb) {
    uint32_t prev = 0;
    bool first = true;
    for (; r < in->nruns; r++, b = 0) {
        const md_run *R = &in->runs[r];
        if (R->style & MS_BREAK) break;
        while (b < R->len) {
            uint32_t cp = 0x4E00;
            int e = R->len;
            if (!(R->style & MS_IMAGE)) {
                if (md_space_char(R->p[b])) { *er = r; *eb = b; return false; }
                e = b + CUI_MAX(1, cui__utf8_decode(R->p + b, R->len - b, &cp));
            }
            if (!first && cui__cjk_break(prev, cp)) { *er = r; *eb = b; return true; }
            first = false;
            prev = cp;
            b = e;
        }
    }
    *er = r; *eb = 0;
    return false;
}

static void md_finish_line(md_lay *L, int *first, float x, float W, int align) {
    if ((align == CUI_TEXT_CENTER || align == CUI_TEXT_RIGHT) && W > x) {   /* left and start stay put */
        float dx = (W - x) * (align == CUI_TEXT_CENTER ? 0.5f : 1.0f);
        for (int k = *first; k < L->n; k++) L->seg[k].x += dx;
    }
    L->widest = CUI_MAX(L->widest, x);
    L->lines++;
    *first = L->n;
}

/* Greedy word wrap across runs. A word that does not fit where it is goes piece by piece when it has Chinese, Japanese
 * or Korean in it (md_piece_end), so its line is filled first; pieces wider than the line break between characters. */
static void md_layout(md_ctx *c, const md_inline *in, const md_font *f, float W, int align, md_lay *L) {
    cui_ctx *ui = c->ui;
    memset(L, 0, sizeof *L);
    float x = 0;
    int first = 0, ri = 0, bi = 0, sp_run = -1, sp_n = 0;
    bool pieces = false;   /* inside a word set piece by piece */
    const char *sp_p = NULL;
    while (ri < in->nruns) {
        const md_run *R = &in->runs[ri];
        if (R->style & MS_BREAK) { md_finish_line(L, &first, x, W, align); x = 0; sp_run = -1; ri++; bi = 0; continue; }
        if (bi >= R->len) { ri++; bi = 0; continue; }
        if (!(R->style & MS_IMAGE) && md_space_char(R->p[bi])) {
            int from = bi;
            bool starts = sp_run < 0;
            if (starts) { sp_run = ri; sp_p = R->p + bi; }
            while (bi < R->len && md_space_char(R->p[bi])) bi++;
            if (starts) sp_n = bi - from;
            continue;
        }
        float ww = 0;
        int er = in->nruns, eb = 0;   /* where what is set now ends: the word, or its piece */
        for (int rj = ri, bj = bi; !pieces && rj < in->nruns; rj++, bj = 0) {
            const md_run *Q = &in->runs[rj];
            if (Q->style & MS_BREAK) break;
            int e = md_word_end(Q, bj);
            if (e > bj) ww += md_piece_w(ui, f, Q, bj, e);
            if (e < Q->len) break;
        }
        float sw = 0;
        if (sp_run >= 0 && x > 0) {
            const md_run *S = &in->runs[sp_run];
            sw = cui__text_width(ui, cui__md_font_of(f, S->style), cui__md_size_of(f, S->style), " ", 1, false);
            if (c->ed.on && sp_n > 1) {   /* several spaces are one, but under the caret as many as there are */
                if (cui__md_on(c, cui__md_src(c, sp_p), cui__md_src_end(c, sp_p, sp_n))) sw *= (float)sp_n;
            }
        }
        if (pieces || x + sw + ww > W) {
            pieces = md_piece_end(in, ri, bi, &er, &eb);
            ww = 0;
            for (int rj = ri, bj = bi; rj < in->nruns && (rj < er || (rj == er && bj < eb)); rj++, bj = 0) {
                const md_run *Q = &in->runs[rj];
                int e = rj == er ? eb : Q->len;
                if (e > bj) ww += md_piece_w(ui, f, Q, bj, e);
            }
        }
        bool one = er == ri || (er == ri + 1 && eb == 0);   /* all in this run: ww is its width */
        if (x > 0 && x + sw + ww > W) { md_finish_line(L, &first, x, W, align); x = 0; sw = 0; }
        if (sw > 0) { 
            if (c->ed.on && (sp_n > 1 || *sp_p != ' ')) {   /* one piece that stands for them all */
                md_seg *g = md_seg_add(ui, L, in, sp_run, " ", 1, x, sw);
                g->u0 = cui__md_src(c, sp_p);
                g->u1 = cui__md_src_end(c, sp_p, sp_n);
            } else md_seg_add(ui, L, in, sp_run, *sp_p == ' ' ? sp_p : " ", 1, x, sw);
            x += sw;
        }
        sp_run = -1;
        bool split = ww > W - x;
        while (ri < in->nruns && (ri < er || (ri == er && bi < eb))) {
            const md_run *Q = &in->runs[ri];
            if (Q->style & MS_BREAK) break;
            int e = md_word_end(Q, bi);
            if (ri == er && e > eb) e = eb;
            if (e > bi) {
                if (!split || (Q->style & MS_IMAGE)) {   /* (a picture is never cut) */
                    float pw = one && pieces ? ww : md_piece_w(ui, f, Q, bi, e);
                    md_seg_add(ui, L, in, ri, Q->p + bi, e - bi, x, pw);
                    x += pw;
                } else {
                    cui_font qf = cui__md_font_of(f, Q->style);
                    float qs = cui__md_size_of(f, Q->style);
                    bool code = (Q->style & MS_CODE) != 0;
                    float x0 = x;
                    if (code && bi == 0) x += f->pad;
                    int chunk = bi, k = bi;
                    while (k < e) {
                        int nk = cui__utf8_next(Q->p, e, k);
                        if (nk <= k) nk = k + 1;
                        float cw = cui__text_width(ui, qf, qs, Q->p + k, nk - k, false);
                        if (x + cw > W && x > 0 && k > chunk) {
                            md_seg_add(ui, L, in, ri, Q->p + chunk, k - chunk, x0, x - x0);
                            md_finish_line(L, &first, x, W, align);
                            x = 0; x0 = 0; chunk = k;
                        }
                        x += cw;
                        k = nk;
                    }
                    if (code && e == Q->len) x += f->pad;
                    md_seg_add(ui, L, in, ri, Q->p + chunk, e - chunk, x0, x - x0);
                }
            }
            if (e < Q->len) { bi = e; break; }
            ri++; bi = 0;
        }
    }
    if (L->n > first) md_finish_line(L, &first, x, W, align);
}

/* ------------------------------------------------------------------------ */
/* Painting                                                                 */
/* ------------------------------------------------------------------------ */


/* Slants the glyphs drawn since v0 around the baseline: a synthesized italic. */
static void md_shear(cui_ctx *ui, int v0, float base) {
    cui_xform x = ui->dl.xform_stack[ui->dl.xform_depth - 1];
    float by = base * ui->scale * x.scale + x.oy;
    for (int v = v0; v < ui->dl.vtx_count; v++) ui->dl.vtx[v].x += MD_SHEAR * (by - ui->dl.vtx[v].y);
}

static void md_paint_inline(cui_ctx *ui, cui_node *n, void *data) {
    md_paint *p = data;
    const md_font *f = &p->f;
    float fh = cui__font_line_height(ui, f->reg, f->size), asc = cui__font_ascent(ui, f->reg, f->size);
    float th = CUI_MAX(1.0f, f->size / 13.0f);
    for (int k = 0; k < p->n; k++) {
        const md_seg *s = &p->seg[k];
        float top = n->rect.y + (float)s->line * f->lh;
        float base = top + (f->lh - fh) * 0.5f + asc;
        float x = n->rect.x + s->x;
        if (s->style & MS_IMAGE) {   /* the app's picture, centered in its line */
            cui_draw_image(ui, s->tex, (cui_rect){ x, top + (f->lh - s->ih) * 0.5f, s->w, s->ih }, (cui_rect){ 0, 0, 1, 1 }, CUI_CORNERS(0), cui__rgba(255, 255, 255, 255));
            continue;
        }
        cui_font font = cui__md_font_of(f, s->style);
        float size = cui__md_size_of(f, s->style);
        bool code_link = s->link >= 0 && p->links[s->link].code;   /* looks like the code it is until the pointer is on it */
        cui_color col = s->style & MS_MARK ? p->mark_c : s->link >= 0 && !code_link ? p->link_c : p->fg;
        float hv = s->link >= 0 ? p->hover[s->link] : 0;
        if (s->style & MS_CODE) {
            float ch = f->mono_size * 1.5f;
            cui_draw_rect(ui, (cui_rect){ x, top + (f->lh - ch) * 0.5f, s->w, ch }, CUI_CORNERS(4), p->code_bg);
        }
        float tx = x + (s->lead ? f->pad : 0);
        int v0 = ui->dl.vtx_count;
        float line = s->style & MS_SUP ? base - f->size * 0.36f : s->style & MS_SUB ? base + f->size * 0.16f : base;
        cui__draw_text_line(ui, font, size, tx, line - cui__font_ascent(ui, font, size), col, s->p, s->len, false);
        if ((s->style & (MS_STRONG | MS_CODE)) == MS_STRONG && f->bold != f->reg && cui__resolve_font(ui, f->bold) == cui__resolve_font(ui, f->reg)) {
            /* the app's text has one weight: a second pass a hair to the right, which is not part of the text (copied once) */
            cui__text_fx_fn fx = ui->text_fx;
            ui->text_fx = NULL;
            cui__draw_text_line(ui, font, size, tx + size * 0.045f, line - cui__font_ascent(ui, font, size), col, s->p, s->len, false);
            ui->text_fx = fx;
        }
        if (s->style & MS_EM) md_shear(ui, v0, base);
        if (s->style & MS_STRIKE) cui_draw_rect(ui, (cui_rect){ x, base - f->size * 0.3f, s->w, th }, CUI_CORNERS(0), col);
        if (s->link >= 0 && !p->links[s->link].note) {
            float a = code_link ? 0.7f * hv : p->underline_rest ? 0.8f + 0.2f * hv : 0.35f + 0.65f * hv;
            cui_draw_rect(ui, (cui_rect){ x, base + CUI_MAX(1.5f, size * 0.14f), s->w, th }, CUI_CORNERS(0), cui_alpha(col, a));
            float fo = p->focus[s->link];
            if (fo > 0.01f) cui__draw_focus_ring(ui, (cui_rect){ x - 2, top + 1, s->w + 4, f->lh - 2 }, CUI_CORNERS(4), fo);
        }
    }
}

const md_paint *cui__md_painted(const cui_node *n) { return n->paint == md_paint_inline ? n->paint_data : NULL; }

int cui__markdown_runs(cui_ctx *ui, const cui_node *n, int node_index, cui__text_run *out, int cap) {
    if (n->paint != md_paint_inline) return 0;
    const md_paint *p = n->paint_data;
    int k = 0;
    for (int i = 0; i < p->n && k < cap; i++) {
        const md_seg *sg = &p->seg[i];
        if (sg->style & MS_IMAGE) continue;   /* a picture: no text to select */
        cui__text_run *r = &out[k++];
        r->r = (cui_rect){ n->rect.x + sg->x, n->rect.y + (float)sg->line * p->f.lh, sg->w, p->f.lh };
        r->s = sg->p;
        r->len = sg->len;
        r->font = cui__md_font_of(&p->f, sg->style);
        r->size = cui__md_size_of(&p->f, sg->style);
        r->pad_left = sg->lead ? p->f.pad : 0;
        r->own_paint = false;
        r->node = node_index;
    }
    return k;
}


void cui__md_paint_marker(cui_ctx *ui, cui_node *n, void *data) {
    md_mark_paint *p = data;
    cui_rect r = n->rect;
    float u = p->f.size / 13.0f;
    if (p->kind == 1) {
        float w = cui__text_width(ui, p->f.reg, p->f.size, p->num, -1, true);
        float fh = cui__font_line_height(ui, p->f.reg, p->f.size);
        cui__draw_text_line(ui, p->f.reg, p->f.size, r.x + r.w - 7 * u - w, r.y + (p->f.lh - fh) * 0.5f, p->c, p->num, -1, true);
        return;
    }
    cui_vec2 c = { r.x + 6 * u, r.y + p->f.lh * 0.5f };
    if (p->kind >= 2) {   /* a task's box that takes no click */
        float s = 14 * u;
        cui_rect b = { r.x + u, r.y + (p->f.lh - s) * 0.5f, s, s };
        if (p->kind == 3) {
            cui_draw_rect(ui, b, CUI_CORNERS(3.5f * u), p->c);
            cui_draw_icon(ui, CUI_ICON_CHECK, b, 11 * u, CUI_C(ui, BACKGROUND));
        } else cui_draw_rect_border(ui, b, CUI_CORNERS(3.5f * u), CUI_TRANSPARENT, p->c, 1.2f * u);
        return;
    }
    int shape = p->depth % 3;
    if (shape == 0) cui_draw_circle(ui, c, 2.5f * u, p->c);
    else if (shape == 1) {
        float rr = 2.75f * u;
        cui_draw_rect_border(ui, (cui_rect){ c.x - rr, c.y - rr, rr * 2, rr * 2 }, CUI_CORNERS(rr), cui__rgba(0, 0, 0, 0), p->c, 1.1f * u);
    } else {
        float rr = 2.25f * u;
        cui_draw_rect(ui, (cui_rect){ c.x - rr, c.y - rr, rr * 2, rr * 2 }, CUI_CORNERS(0.75f), p->c);
    }
}

void cui__md_paint_rail(cui_ctx *ui, cui_node *n, void *data) {
    cui_color *c = data;
    float w = 3.0f * CUI_MAX(0.8f, n->pad[3] / 14.0f);
    cui_draw_rect(ui, (cui_rect){ n->rect.x, n->rect.y, w, n->rect.h }, CUI_CORNERS(w * 0.5f), *c);
}

/* where the top-level blocks were laid out, kept only for a view the app asked (cui_markdown_blocks) */
#define MD_MAX_BLOCKS 512    /* blocks past this are not reported */
#define MD_BLOCKS_STATE 0xB10C5u
typedef struct { int n; cui_markdown_block b[MD_MAX_BLOCKS]; } md_blocks_state;

typedef struct { float w; cui_id id; int nblk; const int *blk_off, *blk_node; } md_root_paint;
static void md_paint_root(cui_ctx *ui, cui_node *n, void *data) {
    md_root_paint *p = data;
    /* laid out for another width than it got: build once more at this one */
    if (fabsf(n->rect.w - p->w) > 0.5f) ui->animating = true;
    /* the blocks' places, from their first node (the gap before a block counts as its own) */
    md_blocks_state *st = p->nblk ? cui__state_lazy(ui, p->id ^ MD_BLOCKS_STATE, sizeof *st, false) : NULL;
    if (!st) return;
    st->n = 0;
    for (int k = 0; k < p->nblk; k++) {
        const cui_node *b = &ui->nodes[p->blk_node[k]];
        float top = b->rect.y - n->rect.y;
        st->b[st->n++] = (cui_markdown_block){ p->blk_off[k], top, 0 };
    }
    for (int k = 0; k < st->n; k++) st->b[k].h = (k + 1 < st->n ? st->b[k + 1].y : n->rect.h) - st->b[k].y;
}

int cui_markdown_blocks(cui_ctx *ui, const char *id_str, cui_markdown_block *out, int cap) {
    md_blocks_state *st = cui_state(ui, cui_make_id(ui, id_str ? id_str : "markdown") ^ MD_BLOCKS_STATE, sizeof *st);   /* asked: kept from now on */
    int n = st->n < cap ? st->n : cap;
    if (n > 0 && out) memcpy(out, st->b, sizeof *out * (size_t)n);
    return n;
}

/* ------------------------------------------------------------------------ */
/* Blocks                                                                   */
/* ------------------------------------------------------------------------ */

/* a paragraph that is one image: "![alt](src)", "![alt](<src> "title")", or that in a link
 * "[![alt](src)](href)"; spaces around. The alt text's and the source's bytes */
static bool md_lone_image(md_line l, const char **src, int *slen, const char **alt, int *alen) {
    const char *s = l.s, *e = l.s + l.len;
    while (s < e && (*s == ' ' || *s == '\t')) s++;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    bool linked = e - s > 3 && s[0] == '[' && s[1] == '!' && s[2] == '[';
    if (linked) s++;
    if (e - s < 5 || s[0] != '!' || s[1] != '[') return false;
    const char *a = s + 2, *p = a;
    int depth = 0;
    for (; p < e; p++) {   /* the alt text's closing bracket, nested ones counted */
        if (*p == '\\' && p + 1 < e) { p++; continue; }
        if (*p == '[') depth++;
        else if (*p == ']') { if (!depth) break; depth--; }
    }
    if (p + 1 >= e || p[1] != '(') return false;
    *alt = a;
    *alen = (int)(p - a);
    const char *u = p + 2;
    while (u < e && *u == ' ') u++;
    const char *ue;
    if (u < e && *u == '<') { u++; ue = u; while (ue < e && *ue != '>') ue++; if (ue >= e) return false; }
    else { ue = u; int par = 0; while (ue < e && *ue != ' ' && (*ue != ')' || par)) { if (*ue == '(') par++; else if (*ue == ')') par--; ue++; } }
    *src = u;
    *slen = (int)(ue - u);
    const char *q = ue < e && *ue == '>' ? ue + 1 : ue;
    int par = 0;
    while (q < e && (*q != ')' || par)) { if (*q == '"') { q++; while (q < e && *q != '"') q++; } else if (*q == '(') par++; else if (*q == ')') par--; if (q < e) q++; }   /* the title */
    if (q >= e) return false;
    q++;   /* past the image's ")" */
    if (linked) {   /* "](href)" and nothing after */
        if (q + 1 >= e || q[0] != ']' || q[1] != '(' || e[-1] != ')') return false;
        return *slen > 0;
    }
    return q == e && *slen > 0;
}


enum { BK_NONE, BK_PARA, BK_HEADING, BK_CODE, BK_LIST, BK_QUOTE, BK_HR, BK_TABLE, BK_HTML, BK_NOTE };

md_font cui__md_make_font(md_ctx *c, float size, cui_font reg, cui_font bold, float lh_mul) {
    md_font f;
    f.reg = reg; f.bold = bold; f.mono = CUI_FONT_MONO;
    f.size = cui__fs(c->ui, size);
    f.mono_size = f.size * (12.0f / 13.0f);
    f.lh = f.size * lh_mul;
    f.pad = 4.0f * f.size / 13.0f;
    return f;
}
md_font cui__md_body(md_ctx *c) { return cui__md_make_font(c, c->body, CUI_FONT_BODY, CUI_FONT_MEDIUM, c->compact ? 1.5f : 1.6f); }

static bool md_tail(md_ctx *c, md_line last) { return c->streaming && last.off + last.len >= c->content_end; }
static bool md_open_line(md_ctx *c, md_line L) { return c->streaming && L.off + L.len >= c->len; }

static void md_space(md_ctx *c, float h) {
    if (h > 0) cui__leaf(c->ui, 0, CUI_PX(1), CUI_PX(h));
}

static float md_gap_before(md_ctx *c, const md_box *b, int prev, int kind, int level) {
    if (prev == BK_NONE) return 0;
    float g = b->tight ? 4 : (c->compact ? 8 : 12);
    if (kind == BK_HEADING) g = c->compact ? 12 : (level <= 2 ? 24 : 18);
    else if (prev == BK_HEADING) g = c->compact ? 4 : 8;
    if (kind == BK_NOTE && prev == BK_NOTE) g = 4;
    if (kind == BK_HR || prev == BK_HR) g = c->compact ? 10 : 16;
    return g * c->u;
}

static cui_id md_link_id(md_ctx *c, int seq) { return cui__hash(&seq, sizeof seq, c->id ^ 0x3D11Au); }

/* Builds a laid out inline block: one painted node, a hit box per link piece. */
/* The pictures among the words: each image link the app gives a texture becomes one MS_IMAGE run in place of its alt
 * text, fitted to the line's height (its shape kept) and to W; the others stay as they are. in itself is not changed. */
static const md_inline *md_pictures(md_ctx *c, const md_inline *in, const md_font *f, float W, md_inline *out) {
    cui_ctx *ui = c->ui;
    bool any = false;
    for (int k = 0; k < in->nlinks && !any; k++) any = in->links[k].image && !in->links[k].pending;
    if (!any) return in;
    md_run *runs = cui__frame_alloc(ui, sizeof(md_run) * (size_t)(in->nruns + 1));
    signed char *got = cui__frame_alloc(ui, (size_t)in->nlinks + 1);   /* 0 not asked, 1 a picture, -1 declined */
    cui_md_picture *pic = cui__frame_alloc(ui, sizeof(cui_md_picture) * (size_t)(in->nlinks + 1));
    if (!runs || !got || !pic) return in;
    int nr = 0, pic_link = -1;   /* the link of the picture just placed: its alt text's other runs dropped */
    float maxh = CUI_MAX(1.0f, f->lh - 2), maxw = CUI_MAX(1.0f, W);
    for (int k = 0; k < in->nruns; k++) {
        const md_run *R = &in->runs[k];
        int li = R->link;
        const md_link *lk = li >= 0 ? &in->links[li] : NULL;
        if (!lk || !lk->image || lk->pending) { runs[nr++] = *R; pic_link = -1; continue; }
        if (!got[li] && lk->e1 && cui__md_on(c, lk->e0, lk->e1)) got[li] = -1;   /* the caret is on it: what it was written as */
        if (!got[li]) got[li] = c->inline_image(ui, c->inline_image_user, lk->url, lk->len, &pic[li]) && pic[li].tex && pic[li].w > 0 && pic[li].h > 0 ? 1 : -1;
        if (got[li] < 0) { runs[nr++] = *R; pic_link = -1; continue; }
        if (pic_link == li) continue;   /* the rest of its alt text */
        pic_link = li;
        float w = pic[li].w, h = pic[li].h;
        if (h > maxh) { w *= maxh / h; h = maxh; }
        if (w > maxw) { h *= maxw / w; w = maxw; }
        md_run *o = &runs[nr++];
        memset(o, 0, sizeof *o);
        o->p = lk->url; o->len = lk->len > 0 ? lk->len : 1; o->style = MS_IMAGE; o->link = -1;   /* (a picture, not a link) */
        o->iw = w; o->ih = h; o->tex = pic[li].tex;
        o->u0 = lk->e0; o->u1 = lk->e1;
    }
    *out = *in;
    out->runs = runs; out->nruns = nr;
    return out;
}

float cui__md_inline_emit(md_ctx *c, const md_inline *in, const md_font *f, cui_color fg, int align, float W) {
    cui_ctx *ui = c->ui;
    md_inline with_pics, none = { NULL, 0, NULL, 0 };
    if (!in) in = &none;
    if (c->inline_image && in->nlinks > 0) in = md_pictures(c, in, f, CUI_MAX(W, 24.0f), &with_pics);
    md_lay L;
    md_layout(c, in, f, CUI_MAX(W, 24.0f), align, &L);
    int base = c->link_seq;
    c->link_seq += in->nlinks;
    float *hover = cui__frame_alloc(ui, sizeof(float) * (size_t)(in->nlinks * 2 + 1)), *focus = hover + in->nlinks;
    cui_id *ids = cui__frame_alloc(ui, sizeof(cui_id) * (size_t)(in->nlinks + 1));
    for (int k = 0; k < in->nlinks; k++) {
        const md_link *lk = &in->links[k];
        bool shown = false;
        for (int q = 0; q < L.n && !shown; q++) shown = L.seg[q].link == k;
        ids[k] = 0;
        if (!shown || lk->pending) continue;   /* nothing to click yet */
        if (lk->e1 && cui__md_on(c, lk->e0, lk->e1) && !(ui->mods & CUI_MOD_PRIMARY)) continue;   /* the caret is in it: a click places the caret */
        cui_id id = md_link_id(c, base + k);
        ids[k] = id;
        if (lk->note) {   /* a footnote's reference: its text while the pointer is on it */
            cui_interact r = cui__interact(ui, id, 0);
            ui->last_id = id;
            cui_tooltip(ui, r.hovered ? cui__frame_strdup(ui, lk->url, lk->len) : "");
            continue;
        }
        cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
        float *st = cui_state(ui, id, sizeof(float) * 2);
        cui__tween(ui, &st[0], r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
        cui__tween(ui, &st[1], r.focus_visible ? 1.0f : 0.0f, CUI__T_FOCUS);
        hover[k] = st[0]; focus[k] = st[1];
        const char *url = NULL;
        if (r.hovered || r.clicked) url = lk->www || lk->mail ? cui__frame_printf(ui, "%s%.*s", lk->www ? "http://" : "mailto:", lk->len, lk->url) : cui__frame_strdup(ui, lk->url, lk->len);
        if (r.hovered) { cui__set_cursor(ui, CUI_CURSOR_HAND); c->res->hovered_link = url; }
        if (r.clicked) { c->res->link = url; c->res->link_code = lk->code; }
        if (!lk->autolink) { ui->last_id = id; cui_tooltip(ui, r.hovered && url ? url : ""); }
    }
    int leaf = cui__leaf(ui, 0, CUI_FILL, CUI_PX((float)L.lines * f->lh));
    md_paint *p = cui__frame_alloc(ui, sizeof *p);
    p->seg = L.seg; p->n = L.n; p->f = *f;
    p->fg = fg; p->link_c = c->custom_color ? fg : c->link_c; p->code_bg = c->code_bg; p->mark_c = c->ed.mark_c;
    p->hover = hover; p->focus = focus; p->links = in->links;
    p->underline_rest = c->custom_color;
    ui->nodes[leaf].paint = md_paint_inline;
    ui->nodes[leaf].paint_data = p;
    if (in->nlinks > 0) {
        cui__open(ui, leaf);
        for (int q = 0; q < L.n; q++) {
            const md_seg *s = &L.seg[q];
            if (s->link < 0 || !ids[s->link]) continue;
            float x0 = s->x, x1 = s->x + s->w;
            while (q + 1 < L.n && L.seg[q + 1].link == s->link && L.seg[q + 1].line == s->line) { q++; x1 = L.seg[q].x + L.seg[q].w; }
            int a = cui__absolute(ui, ids[s->link], x0, (float)s->line * f->lh, CUI_MAX(1.0f, x1 - x0), f->lh);
            cui__mark_interactive(ui, a, in->links[s->link].note ? 0 : CUI_IF_FOCUSABLE);
        }
        cui__close(ui);
    }
    return c->fit ? md_runs_width(ui, in, f) : 0;
}

float cui__md_inline_block(md_ctx *c, const char *s, int n, const md_font *f, cui_color fg, bool tail, float W, int align) {
    md_inline in = md_parse_inline(c, s, n, tail);
    return cui__md_inline_emit(c, &in, f, fg, align, W);
}

/* Joins paragraph lines: soft breaks become spaces, hard breaks '\n'. */
const char *cui__md_join(md_ctx *c, const md_line *L, int n, int *out_len) {
    if (n == 1) {
        md_line T = md_trim(L[0]);
        *out_len = T.len;
        return T.s;
    }
    int total = n;
    for (int k = 0; k < n; k++) total += L[k].len;
    char *buf = cui__frame_alloc(c->ui, (size_t)total + 1);
    int o = 0, nf = 0;
    md_from *from = c->ed.on ? cui__md_copy(c, buf, 0, 2 * n) : NULL;
    for (int k = 0; k < n; k++) {
        int b;
        md_indent(L[k], &b);
        md_line T = md_skip(L[k], b);
        int e = T.len, sp = 0;
        while (e > 0 && md_sp(T.s[e - 1])) { e--; sp++; }
        bool last = k == n - 1, hard = false;
        if (!last) {
            if (sp >= 2) hard = true;
            else if (sp == 0 && e > 0 && T.s[e - 1] == '\\') { hard = true; e--; }
        }
        if (from && nf) from[nf - 1].end = T.off;   /* the break before it, up to its first word */
        if (from) from[nf++] = (md_from){ o, T.off, -1 };
        memcpy(buf + o, T.s, (size_t)e);
        o += e;
        if (from && !last) from[nf++] = (md_from){ o, T.off + e, -1 };
        if (!last) buf[o++] = hard ? '\n' : ' ';
    }
    buf[o] = 0;
    if (from) { c->ed.copy[c->ed.ncopy - 1].len = o; cui__md_copied(c, nf); }
    *out_len = o;
    return buf;
}

static float md_paragraph(md_ctx *c, const md_box *b, const md_line *L, int n) {
    int len;
    const char *s = cui__md_join(c, L, n, &len);
    md_font f = cui__md_body(c);
    if (b->strong) f.reg = f.bold;
    return cui__md_inline_block(c, s, len, &f, b->fg, md_tail(c, L[n - 1]), b->w, b->align);
}

float cui__md_heading(md_ctx *c, const md_box *b, int level, const char *s, int len, bool tail) {
    cui_theme *t = &c->ui->theme;
    float scale = c->body / t->text_body;
    float size;
    if (c->compact) size = level == 1 ? t->heading[3] : level == 2 ? t->text_lg : t->text_body;
    else size = level == 1 ? t->heading[1] : level == 2 ? t->heading[2] : level == 3 ? t->heading[3] : level == 4 ? t->text_lg : t->text_body;
    size *= scale;
    cui_font font = size >= 26 ? CUI_FONT_DISPLAY : CUI_FONT_MEDIUM;
    md_font f = cui__md_make_font(c, size, font, font, size >= 26 ? 1.2f : 1.35f);
    md_inline in = md_parse_inline(c, s, len, tail);
    if (c->ed.pre.s || c->ed.post.s) {   /* the caret is on it: its marks around its words */
        md_run *r = cui__frame_alloc(c->ui, sizeof *r * (size_t)(in.nruns + 3));
        int k = 0;
        if (c->ed.pre.s) md_emit(r, &k, c->ed.pre.s, c->ed.pre.len, MS_MARK, -1);
        if (in.nruns) memcpy(r + k, in.runs, sizeof *r * (size_t)in.nruns);
        k += in.nruns;
        if (c->ed.post.s && c->ed.post_line) md_emit(r, &k, c->ed.post.s, 0, MS_BREAK, -1);
        if (c->ed.post.s) md_emit(r, &k, c->ed.post.s, c->ed.post.len, MS_MARK, -1);
        in.runs = r;
        in.nruns = k;
        c->ed.pre.s = c->ed.post.s = NULL;
    }
    return cui__md_inline_emit(c, &in, &f, level >= 6 ? c->fg2 : b->fg, b->align, b->w);
}

static void md_lower(char *d, const char *s, int n) {
    for (int k = 0; k < n; k++) d[k] = (s[k] >= 'A' && s[k] <= 'Z') ? (char)(s[k] - 'A' + 'a') : s[k];
    d[n] = 0;
}

float cui__md_code(md_ctx *c, const md_line *L, int n, int strip, md_line lang) {
    cui_ctx *ui = c->ui;
    int total = n + 1;
    for (int k = 0; k < n; k++) total += L[k].len;
    char *buf = cui__frame_alloc(ui, (size_t)total);
    int o = 0, nf = 0, copy = -1;
    float widest = 0;
    md_from *from = c->ed.on ? cui__md_copy(c, buf, 0, 2 * n) : NULL;
    if (from) copy = c->ed.ncopy - 1;
    for (int k = 0; k < n; k++) {
        md_line T = md_strip_cols(L[k], strip);
        if (from) {
            if (nf) from[nf - 1].end = T.off;
            from[nf++] = (md_from){ o, T.off, -1 };
            if (k < n - 1) from[nf++] = (md_from){ o + T.len, T.off + T.len, -1 };
        }
        memcpy(buf + o, T.s, (size_t)T.len);
        o += T.len;
        if (k < n - 1) buf[o++] = '\n';
        if (c->fit) widest = CUI_MAX(widest, cui__text_width(ui, CUI_FONT_MONO, cui__fs(ui, c->body), T.s, T.len, true));
    }
    buf[o] = 0;
    char *lg = cui__frame_alloc(ui, 24);
    if (lang.len > 0 && lang.len < 24) md_lower(lg, lang.s, lang.len);
    else memcpy(lg, "text", 5);
    md_line fence[2] = { c->ed.open, c->ed.close };
    bool open = false;   /* the caret is in it: its fences shown in place of its title */
    c->ed.open.s = c->ed.close.s = NULL;
    md_block *block = NULL;
    if (from) {
        c->ed.copy[copy].len = o;
        cui__md_copied(c, nf);
        md_line a = fence[0].s ? fence[0] : n ? L[0] : (md_line){ NULL, 0, 0 }, z = fence[1].s ? fence[1] : n ? L[n - 1] : a;
        open = a.s && cui__md_on(c, a.off, z.off + z.len);
        if (fence[0].s) { block = cui__md_block_begin(c, CUI_MD_CODE, a.off, z.off + z.len); block->open = open; }
        if (open && fence[0].s) cui__md_raw_line(c, fence[0], 1e6f);
        if (!open && fence[0].s && c->code_block) {
            int part = cui__md_part(c, a.off, z.off + z.len, -1, false);
            bool built = c->code_block(ui, c->code_block_user, lg, buf, o, c->code_seq);
            cui__md_part_end(c, part);
            if (built) { block->node1 = ui->node_count; c->code_seq++; return c->fit ? widest + 42 : 0; }
            c->ed.npart--;
        }
    } else if (c->code_block && c->code_block(ui, c->code_block_user, lg, buf, o, c->code_seq)) {   /* the app built it */
        c->code_seq++;
        return c->fit ? widest + 42 : 0;
    }
    cui_code_opts co;
    memset(&co, 0, sizeof co);
    co.lang = lg;
    co.size = c->body;
    if (c->code_spans) co.spans = c->code_spans(c->code_spans_user, lg, buf, o, &co.span_count);
    if (!co.spans) co.span_count = 0;
    co.no_header = open && fence[0].s;
    int part = from && n ? cui__md_part(c, 0, 0, copy, false) : -1;
    cui_code_block_ex(ui, cui__frame_printf(ui, "code%d", c->code_seq++), buf, &co);
    if (part >= 0) cui__md_part_end(c, part);
    if (open && fence[1].s) cui__md_raw_line(c, fence[1], 1e6f);
    if (block) block->node1 = ui->node_count;
    return c->fit ? widest + 42 : 0;
}

/* ---- block starts ---- */

typedef struct { bool ordered; char ch; int num, w; } md_marker;

static bool md_list_marker(md_line T, md_marker *m) {
    if (T.len < 1) return false;
    char c0 = T.s[0];
    if (c0 == '-' || c0 == '*' || c0 == '+') {
        if (T.len > 1 && !md_sp(T.s[1])) return false;
        m->ordered = false; m->ch = c0; m->num = 0; m->w = 1;
        return true;
    }
    int i = 0, num = 0;
    while (i < T.len && i < 9 && T.s[i] >= '0' && T.s[i] <= '9') { num = num * 10 + (T.s[i] - '0'); i++; }
    if (i == 0 || i >= T.len || (T.s[i] != '.' && T.s[i] != ')')) return false;
    if (i + 1 < T.len && !md_sp(T.s[i + 1])) return false;
    m->ordered = true; m->ch = T.s[i]; m->num = num; m->w = i + 1;
    return true;
}

static bool md_hrule(md_line T) {
    char ch = 0;
    int k = 0;
    for (int i = 0; i < T.len; i++) {
        char x = T.s[i];
        if (md_sp(x)) continue;
        if (!ch) { if (x != '-' && x != '*' && x != '_') return false; ch = x; }
        else if (x != ch) return false;
        k++;
    }
    return k >= 3;
}

/* setext underline: 1 for ===, 2 for ---, else 0 */
static int md_setext(md_line T) {
    T = md_trim(T);
    if (T.len < 1 || (T.s[0] != '=' && T.s[0] != '-')) return 0;
    for (int i = 0; i < T.len; i++) if (T.s[i] != T.s[0]) return 0;
    return T.s[0] == '=' ? 1 : 2;
}

static bool md_atx(md_line T, int *level, md_line *content) {
    int k = 0;
    while (k < T.len && T.s[k] == '#') k++;
    if (k < 1 || k > 6 || (k < T.len && !md_sp(T.s[k]))) return false;
    md_line C = md_trim(md_skip(T, k));
    int h = C.len;
    while (h > 0 && C.s[h - 1] == '#') h--;
    if (h < C.len && (h == 0 || md_sp(C.s[h - 1]))) { C.len = h; while (C.len > 0 && md_sp(C.s[C.len - 1])) C.len--; }
    *level = k; *content = C;
    return true;
}

static bool md_fence(md_line T, char *ch, int *flen, md_line *info) {
    if (T.len < 3 || (T.s[0] != '`' && T.s[0] != '~')) return false;
    int k = 0;
    while (k < T.len && T.s[k] == T.s[0]) k++;
    if (k < 3) return false;
    md_line I = md_trim(md_skip(T, k));
    if (T.s[0] == '`' && md_has(I, '`')) return false;
    int w = 0;
    while (w < I.len && !md_sp(I.s[w])) w++;
    I.len = w;
    *ch = T.s[0]; *flen = k; *info = I;
    return true;
}

static bool md_fence_close(md_line L, char ch, int flen) {
    int b;
    if (md_indent(L, &b) >= 4) return false;
    md_line T = md_skip(L, b);
    int k = 0;
    while (k < T.len && T.s[k] == ch) k++;
    return k >= flen && md_blank(md_skip(T, k));
}

/* Does line L start a block that ends a paragraph? */
static bool md_interrupts(md_line L, bool html) {
    int b;
    if (md_blank(L) || md_indent(L, &b) >= 4) return false;
    md_line T = md_skip(L, b), I;
    char ch;
    int k;
    if (md_fence(T, &ch, &k, &I) || md_atx(T, &k, &I) || T.s[0] == '>' || md_hrule(T)) return true;
    if (html && cui__md_html_start(T)) return true;
    md_marker m;
    if (md_list_marker(T, &m)) return !md_blank(md_skip(T, m.w)) && (!m.ordered || m.num == 1);
    return false;
}

static int md_cells(md_line T, md_line *cells, int max) {
    T = md_trim(T);
    int i = 0, n = T.len;
    if (i < n && T.s[i] == '|') i++;
    if (n > i && T.s[n - 1] == '|' && !(n - 2 >= i && T.s[n - 2] == '\\')) n--;
    int count = 0, st = i;
    for (int k = i; k <= n; k++) {
        if (k == n || (T.s[k] == '|' && !(k > i && T.s[k - 1] == '\\'))) {
            if (count < max) {
                md_line C = { T.s + st, k - st, T.off + st };
                cells[count] = md_trim(C);
            }
            count++;
            st = k + 1;
        }
    }
    return count;
}

/* Alignment row: column count, or 0. partial accepts an unfinished last cell. */
static int md_delim_row(md_line T, uint8_t *align, int max, bool partial) {
    md_line cells[MD_MAX_COLS];
    if (!md_has(T, '|') || (!md_has(T, '-') && !partial)) return 0;
    int n = md_cells(T, cells, MD_MAX_COLS);
    for (int k = 0; k < n && k < MD_MAX_COLS; k++) {
        md_line C = cells[k];
        bool left = C.len > 0 && C.s[0] == ':', right = C.len > 1 && C.s[C.len - 1] == ':';
        int dashes = 0;
        for (int q = left ? 1 : 0; q < C.len - (right ? 1 : 0); q++) { if (C.s[q] != '-') return 0; dashes++; }
        if (!dashes && !(partial && k == n - 1)) return 0;
        if (k < max) align[k] = (uint8_t)(left && right ? CUI_TEXT_CENTER : right ? CUI_TEXT_RIGHT : CUI_TEXT_LEFT);
    }
    return n;
}

/* A table starts at line i: header cells and their alignments. */
static int md_table_at(md_ctx *c, const md_line *L, int n, int i, uint8_t *align) {
    md_line H = L[i];
    if (md_blank(H) || md_indent(H, NULL) >= 4 || !md_has(H, '|')) return 0;
    md_line cells[MD_MAX_COLS];
    int nh = md_cells(H, cells, MD_MAX_COLS);
    for (int k = 0; k < MD_MAX_COLS; k++) align[k] = CUI_TEXT_LEFT;
    if (i + 1 < n && md_indent(L[i + 1], NULL) < 4) {
        bool partial = md_open_line(c, L[i + 1]);
        int nd = md_delim_row(L[i + 1], align, MD_MAX_COLS, partial);
        if (nd == nh || (partial && nd > 0 && nd <= nh)) return nh;
    }
    /* still arriving: a header row that waits for its alignment row */
    if (md_open_line(c, H) && md_trim(H).s[0] == '|') return nh;
    return 0;
}

static int md_list(md_ctx *c, const md_box *b, const md_line *L, int n, int i, float *nat) {
    cui_ctx *ui = c->ui;
    typedef struct { int start, end, content_col; md_line first; bool task, checked; int task_off, gap; } md_item;   /* gap: the blank line after it with the caret on, -1 none */
    md_item *items = cui__frame_alloc(ui, sizeof(md_item) * (size_t)(n - i + 1));
    int count = 0;
    bool loose = false;
    md_marker m0;
    memset(&m0, 0, sizeof m0);
    int j = i;
    while (j < n) {
        int bytes, ind = md_indent(L[j], &bytes);
        md_line T = md_skip(L[j], bytes);
        md_marker m;
        if (ind >= 4 || !md_list_marker(T, &m)) break;
        if (count > 0 && (m.ordered != m0.ordered || m.ch != m0.ch)) break;
        if (count == 0) m0 = m;
        md_item *it = &items[count++];
        md_line R = md_skip(T, m.w);
        int sb, sp = md_indent(R, &sb);
        if (md_blank(R)) { it->content_col = ind + m.w + 1; R = md_skip(R, R.len); }
        else if (sp > 4) { it->content_col = ind + m.w + 1; R = md_skip(R, 1); }
        else { it->content_col = ind + m.w + sp; R = md_skip(R, sb); }
        /* task item: [ ], [x] or [X] then a space or the end */
        it->task = false;
        if (R.len >= 3 && R.s[0] == '[' && R.s[2] == ']' && (R.s[1] == ' ' || R.s[1] == 'x' || R.s[1] == 'X') && (R.len == 3 || md_sp(R.s[3]))) {
            it->task = true; it->checked = R.s[1] != ' '; it->task_off = R.off + 1;
            R = md_skip(R, R.len > 3 ? 4 : 3);
        }
        it->first = R;
        it->start = j;
        int last = j;
        j++;
        while (j < n) {
            if (md_blank(L[j])) { j++; continue; }
            int ib, indj = md_indent(L[j], &ib);
            md_line Tj = md_skip(L[j], ib);
            md_marker mj;
            bool marker = indj < 4 + ind && md_list_marker(Tj, &mj);
            if (indj >= it->content_col) {}
            else if (marker && indj > ind) {}                 /* nested a little short of the content column */
            else if (j == last + 1 && !md_interrupts(L[j], c->html) && !marker) {}   /* lazy continuation */
            else break;
            last = j;
            j++;
        }
        it->end = last + 1;
        for (int q = it->start + 1; q < it->end; q++) if (md_blank(L[q])) loose = true;
        it->gap = -1;
        /* the next item follows, maybe after blank lines */
        int k = it->end;
        while (k < n && md_blank(L[k])) k++;
        if (k >= n) { j = it->end; break; }
        int kb, indk = md_indent(L[k], &kb);
        md_marker mk;
        if (indk >= 4 || !md_list_marker(md_skip(L[k], kb), &mk) || mk.ordered != m0.ordered || mk.ch != m0.ch) { j = it->end; break; }
        if (k > it->end) loose = true;
        for (int q = it->end; q < k && c->ed.on; q++) if (cui__md_on_line(c, L[q])) it->gap = q;
        j = k;
    }
    if (count == 0) return i + 1;
    md_font f = cui__md_body(c);
    float u = c->u;
    bool any_task = false;
    for (int k = 0; k < count; k++) any_task |= items[k].task;
    float colw = 18 * u;
    const char *last_num = NULL;
    if (m0.ordered) {
        last_num = cui__frame_printf(ui, "%d%c", m0.num + count - 1, m0.ch);
        colw = CUI_MAX(colw, cui__text_width(ui, f.reg, f.size, last_num, -1, true) + 9 * u);
    }
    if (any_task) colw = CUI_MAX(colw, 26.0f * CUI_MAX(1.0f, u));
    int list = cui__node_new(ui, 0);
    ui->nodes[list].w = CUI_FILL;
    ui->nodes[list].gap = (loose ? 10 : (c->compact ? 3 : 4)) * u;
    cui__open(ui, list);
    float best = 0;
    for (int k = 0; k < count; k++) {
        md_item *it = &items[k];
        int row = cui__node_new(ui, 0);
        cui_node *rn = &ui->nodes[row];
        rn->dir = CUI_ROW; rn->align = CUI_ALIGN_START; rn->w = CUI_FILL;
        cui__open(ui, row);
        int mk = cui__leaf(ui, 0, CUI_PX(colw), CUI_PX(f.lh));
        if (it->task && !c->tasks_fixed) {
            cui_node *mn = &ui->nodes[mk];
            mn->dir = CUI_ROW; mn->align = CUI_ALIGN_CENTER;
            cui__open(ui, mk);
            bool v = it->checked;
            if (cui_checkbox_ex(ui, cui__frame_printf(ui, "##task%d", it->task_off), &v, NULL)) {
                c->res->task_offset = it->task_off;
                c->res->task_checked = v;
                int line = 1;
                for (int q = 0; q < it->task_off && q < c->len; q++) if (c->src[q] == '\n') line++;
                c->res->task_line = line;
            }
            cui__close(ui);
        } else {
            md_mark_paint *mp = cui__frame_alloc(ui, sizeof *mp);
            mp->kind = it->task ? 2 + it->checked : m0.ordered ? 1 : 0;
            mp->depth = b->depth;
            mp->c = c->marker_c;
            mp->f = f;
            if (mp->kind == 1) mp->num = cui__frame_printf(ui, "%d%c", m0.num + k, m0.ch);
            ui->nodes[mk].paint = cui__md_paint_marker;
            ui->nodes[mk].paint_data = mp;
        }
        /* the item's lines with the list prefix removed */
        int nl = it->end - it->start;
        md_line *sub = cui__frame_alloc(ui, sizeof(md_line) * (size_t)nl);
        sub[0] = it->first;
        for (int q = 1; q < nl; q++) {
            md_line Lq = L[it->start + q];
            int qi = md_indent(Lq, NULL);
            sub[q] = md_blank(Lq) ? md_skip(Lq, Lq.len) : md_strip_cols(Lq, CUI_MIN(qi, it->content_col));
        }
        int col = cui__node_new(ui, 0);
        ui->nodes[col].w = CUI_FILL;
        cui__open(ui, col);
        md_box cb = { b->w - colw, b->depth + 1, !loose, it->task && it->checked ? c->fg2 : b->fg, b->align };
        float w = 0;
        if (c->ed.on && nl == 1 && md_blank(sub[0])) cui__md_empty_line(c, sub[0], f.lh);   /* nothing in it yet: the caret's place */
        else w = cui__md_blocks(c, sub, nl, &cb);
        cui__close(ui);
        cui__close(ui);
        if (it->gap >= 0) cui__md_empty_line(c, L[it->gap], f.lh);
        best = CUI_MAX(best, w + colw);
    }
    cui__close(ui);
    if (nat) *nat = best;
    return j;
}

/* "[!NOTE]" and GitHub's other four alone on a quote's first line: which; -1 none */
static int md_alert(md_line T) {
    static const char *const kind[5] = { "[!note]", "[!tip]", "[!important]", "[!warning]", "[!caution]" };
    T = md_trim(T);
    for (int k = 0; k < 5; k++) {
        int l = (int)strlen(kind[k]), i = 0;
        if (T.len != l) continue;
        while (i < l && cui__ascii_lower(T.s[i]) == kind[k][i]) i++;
        if (i == l) return k;
    }
    return -1;
}

/* a footnote's definition at L[i]: its label, then its text (the lines after it that are indented, or go on with it) */
static int md_footnote(md_ctx *c, const md_box *b, const md_def *d, const md_line *L, int n, int i, float *nat) {
    cui_ctx *ui = c->ui;
    md_line *sub = cui__frame_alloc(ui, sizeof(md_line) * (size_t)(n - i)), T, x;
    int count = 0, j = i + 1;
    md_def next;
    sub[count++] = (md_line){ d->url, d->ulen, L[i].off + (int)(d->url - L[i].s) };
    for (; j < n; j++) {
        if (md_blank(L[j])) {   /* more of it only when what follows is indented */
            int k = j;
            while (k < n && md_blank(L[k])) k++;
            if (k >= n || md_indent(L[k], NULL) < 4) break;
            sub[count++] = md_skip(L[j], L[j].len);
            continue;
        }
        int bytes, ind = md_indent(L[j], &bytes);
        T = md_skip(L[j], bytes);
        if (ind < 4 && (md_interrupts(L[j], c->html) || md_def_line(T, &next))) break;
        x = md_strip_cols(L[j], 4);
        sub[count++] = x;
    }
    float u = c->u;
    md_mark_paint *mp = cui__frame_alloc(ui, sizeof *mp);
    memset(mp, 0, sizeof *mp);
    mp->kind = 1;
    mp->c = c->marker_c;
    mp->f = cui__md_body(c);
    mp->num = cui__frame_printf(ui, "%.*s.", d->llen, d->label);
    float colw = cui__clampf(cui__text_width(ui, mp->f.reg, mp->f.size, mp->num, -1, true) + 9 * u, 18 * u, b->w * 0.4f);
    int row = cui__node_new(ui, 0);
    ui->nodes[row].dir = CUI_ROW;
    ui->nodes[row].align = CUI_ALIGN_START;
    ui->nodes[row].w = CUI_FILL;
    cui__open(ui, row);
    int mk = cui__leaf(ui, 0, CUI_PX(colw), CUI_PX(mp->f.lh));
    ui->nodes[mk].paint = cui__md_paint_marker;
    ui->nodes[mk].paint_data = mp;
    int col = cui__node_new(ui, 0);
    ui->nodes[col].w = CUI_FILL;
    cui__open(ui, col);
    md_box ib = { b->w - colw, b->depth + 1, true, c->fg2, b->align, false };
    float w = cui__md_blocks(c, sub, count, &ib);
    cui__close(ui);
    cui__close(ui);
    if (nat) *nat = w + colw;
    return j;
}

/* the definitions of a text, wherever they stand outside fenced code (the first of a label counts) */
static void md_collect_defs(md_ctx *c, const char *text, int len) {
    bool any = false;   /* most texts have none: "]:" looked for first */
    for (const char *p = text, *e = text + len; !any && p < e && (p = memchr(p, ']', (size_t)(e - p))) != NULL; p++) any = p + 1 < e && p[1] == ':';
    if (!any) return;
    if (!c->defs) c->defs = cui__frame_alloc(c->ui, sizeof(md_def) * MD_MAX_DEFS);
    char fch = 0;
    int flen = 0;
    for (int at = 0; at < len && c->ndefs < MD_MAX_DEFS;) {
        const char *nl = memchr(text + at, '\n', (size_t)(len - at));
        int e = nl ? (int)(nl - text) : len, bytes;
        md_line Ln = { text + at, e - at, at }, info;
        if (Ln.len && Ln.s[Ln.len - 1] == '\r') Ln.len--;
        at = e + 1;
        if (fch) { if (md_fence_close(Ln, fch, flen)) fch = 0; continue; }
        if (md_indent(Ln, &bytes) >= 4) continue;
        md_line T = md_skip(Ln, bytes);
        md_def d;
        if (md_fence(T, &fch, &flen, &info)) continue;
        fch = 0;
        if (md_def_line(T, &d) && !md_find_def(c, d.label, d.llen, d.note)) c->defs[c->ndefs++] = d;
    }
}

static int md_quote(md_ctx *c, const md_box *b, const md_line *L, int n, int i, float *nat) {
    cui_ctx *ui = c->ui;
    md_line *sub = cui__frame_alloc(ui, sizeof(md_line) * (size_t)(n - i));
    int count = 0, j = i;
    bool prev_text = false;
    while (j < n) {
        int bytes, ind = md_indent(L[j], &bytes);
        md_line T = md_skip(L[j], bytes);
        if (ind < 4 && T.len > 0 && T.s[0] == '>') {
            T = md_skip(T, 1);
            if (T.len > 0 && md_sp(T.s[0])) T = md_skip(T, 1);
            sub[count++] = T;
            prev_text = !md_blank(T);
        } else if (prev_text && !md_blank(L[j]) && !md_interrupts(L[j], c->html)) {
            sub[count++] = L[j];   /* lazy continuation of a quoted paragraph */
        } else break;
        j++;
    }
    float u = c->u;
    int alert = count ? md_alert(sub[0]) : -1;
    int q = cui__node_new(ui, 0);
    cui_node *qn = &ui->nodes[q];
    qn->w = CUI_FILL;
    qn->pad[3] = 14 * u;
    cui_color *rc = cui__frame_alloc(ui, sizeof *rc);
    *rc = c->rail_c;
    qn->paint = cui__md_paint_rail;
    qn->paint_data = rc;
    cui__open(ui, q);
    md_box qb = { b->w - 14 * u, b->depth + 1, false, c->fg2, b->align };
    if (alert >= 0) {   /* its kind's color, and a line that names it */
        static const char *const icon[5] = { CUI_ICON_INFO, CUI_ICON_ZAP, CUI_ICON_MESSAGE_SQUARE, CUI_ICON_TRIANGLE_ALERT, CUI_ICON_CIRCLE_ALERT };
        cui_color tone = alert == 0 ? CUI_C(ui, INFO) : alert == 1 ? CUI_C(ui, SUCCESS) : alert == 2 ? CUI_C(ui, ACCENT_STRONG) : alert == 3 ? CUI_C(ui, WARNING) : CUI_C(ui, DANGER);
        *rc = tone;
        qb.fg = b->fg;
        md_font f = cui__md_body(c);
        int row = cui__node_new(ui, 0);
        ui->nodes[row].dir = CUI_ROW;
        ui->nodes[row].align = CUI_ALIGN_CENTER;
        ui->nodes[row].gap = 6 * u;
        ui->nodes[row].h = CUI_PX(f.lh);
        cui__open(ui, row);
        cui__icon_node(ui, icon[alert], 14 * u, tone);
        cui__text_node(ui, cui__alert_text(ui, alert), -1, CUI_FONT_MEDIUM, f.size, tone, false);
        cui__close(ui);
        sub++;
        count--;
        if (count) md_space(c, 4 * u);
    }
    float w = cui__md_blocks(c, sub, count, &qb);
    cui__close(ui);
    if (nat) *nat = w + 14 * u;
    return j;
}

/* a cell's text with "\\|" as "|", in code too (as GitHub has it) */
static md_line md_unpipe(md_ctx *c, md_line C) {
    int k = 0;
    while (k + 1 < C.len && !(C.s[k] == '\\' && C.s[k + 1] == '|')) k++;
    if (k + 1 >= C.len) return C;
    char *d = cui__frame_alloc(c->ui, (size_t)C.len + 1);
    int o = 0;
    for (k = 0; k < C.len; k++) {
        if (C.s[k] == '\\' && k + 1 < C.len && C.s[k + 1] == '|') k++;
        d[o++] = C.s[k];
    }
    d[o] = 0;
    if (c->ed.on) {   /* where each part of it is in the text: "\\|" one unit */
        int bars = 0, nf = 0, at = 0;
        for (k = 0; k + 1 < C.len; k++) if (C.s[k] == '\\' && C.s[k + 1] == '|') { bars++; k++; }
        md_from *from = cui__md_copy(c, d, o, 2 * bars + 1);
        from[nf++] = (md_from){ 0, C.off, -1 };
        for (k = 0; k < C.len; k++, at++)
            if (C.s[k] == '\\' && k + 1 < C.len && C.s[k + 1] == '|') {
                from[nf++] = (md_from){ at, C.off + k, C.off + k + 2 };
                k++;
                from[nf++] = (md_from){ at + 1, C.off + k + 1, -1 };
            }
        cui__md_copied(c, nf);
    }
    return (md_line){ d, o, C.off };
}

/* a header cell: its words styled as a body cell's are, links and code too (cui_table_opts.header) */
/* an edited view's: the caret's place in a cell with nothing in it, after the space its "|" has */
static void md_cell_emit(md_ctx *c, const md_inline *in, md_line raw, const md_font *f, cui_color fg, int align, float W) {
    if (!c->ed.on || in->nruns) { cui__md_inline_emit(c, in, f, fg, align, W); return; }
    int k = 0;
    while (raw.off - k > 0 && md_sp(raw.s[-k - 1])) k++;
    if (k > 1) { raw.s -= k - 1; raw.off -= k - 1; }
    raw.len = 0;
    cui__md_empty_line(c, raw, f->lh);
}
typedef struct { const md_line *raw; md_ctx *c; const md_inline *cells; int n; const md_font *f; const uint8_t *align; const float *colw; md_block *block; } md_head;
static void md_head_cell(cui_ctx *ui, void *user, int k) {
    const md_head *h = user;
    if (h->block) { h->block->col[k] = cui__current(ui); if (!k) h->block->row[0] = ui->nodes[cui__current(ui)].parent; }
    if (k < h->n) md_cell_emit(h->c, &h->cells[k], h->raw[k], h->f, h->c->fg2, h->align[k], h->colw[k] - 16);
}

static int md_table(md_ctx *c, const md_box *b, const md_line *L, int n, int i, int ncols, const uint8_t *align, float *nat) {
    cui_ctx *ui = c->ui;
    if (ncols > MD_MAX_COLS) ncols = MD_MAX_COLS;
    bool has_delim = i + 1 < n && md_delim_row(L[i + 1], (uint8_t[MD_MAX_COLS]){ 0 }, MD_MAX_COLS, md_open_line(c, L[i + 1])) > 0;
    int j = i + (has_delim ? 2 : 1);
    while (j < n && !md_blank(L[j]) && md_has(L[j], '|')) j++;
    int nrows = j - i - (has_delim ? 2 : 1);
    md_font f = cui__md_body(c);
    md_font hf = cui__md_make_font(c, c->ui->theme.text_sm * c->body / c->ui->theme.text_body, CUI_FONT_MEDIUM, CUI_FONT_MEDIUM, 1.3f);
    md_inline *cells = cui__frame_alloc(ui, sizeof(md_inline) * (size_t)((nrows + 1) * ncols));
    int *rowc = cui__frame_alloc(ui, sizeof(int) * (size_t)(nrows + 1));
    float *colw = cui__frame_alloc(ui, sizeof(float) * (size_t)ncols * 2), *floor_w = colw + ncols;
    md_line raw_one[MD_MAX_COLS], *raws = c->ed.on ? cui__frame_alloc(ui, sizeof(md_line) * (size_t)((nrows + 1) * MD_MAX_COLS)) : NULL;
    for (int r = 0; r <= nrows; r++) {
        md_line *raw = raws ? raws + r * MD_MAX_COLS : raw_one;
        md_line R = L[r == 0 ? i : i + (has_delim ? 2 : 1) + r - 1];
        int nc = md_cells(R, raw, MD_MAX_COLS);
        rowc[r] = CUI_MIN(nc, ncols);
        bool tail = r == nrows && md_tail(c, R);
        for (int k = 0; k < rowc[r]; k++) {
            md_inline *in = &cells[r * ncols + k];
            md_line C = c->ed.on && cui__md_reveal_in(c, raw[k].s, raw[k].len) >= 0 ? raw[k] : md_unpipe(c, raw[k]);   /* (the caret's cell: as written) */
            *in = md_parse_inline(c, C.s, C.len, tail && k == rowc[r] - 1);
            float w = md_runs_width(ui, in, r == 0 ? &hf : &f);
            if (r == 0) { floor_w[k] = w + 16; colw[k] = w + 16; }
            else colw[k] = CUI_MAX(colw[k], w + 16);
        }
    }
    float total = 18, u = c->u;
    for (int k = 0; k < ncols; k++) {
        floor_w[k] = CUI_MAX(floor_w[k], 48.0f * u);
        colw[k] = cui__clampf(colw[k], 48.0f * u, 360.0f * u);
        total += colw[k];
    }
    float natural = total;
    float avail = b->w;
    if (total < avail) {   /* fill the width, wider columns taking more */
        float extra = avail - total, sum = total - 18;
        for (int k = 0; k < ncols; k++) colw[k] += extra * colw[k] / sum;
    } else if (total > avail) {   /* narrow: long cells wrap first, then the table scrolls */
        for (int pass = 0; pass < 4 && total > avail + 0.5f; pass++) {
            float give = 0;
            for (int k = 0; k < ncols; k++) give += CUI_MAX(0.0f, colw[k] - CUI_MAX(floor_w[k], 120.0f * u));
            if (give <= 0) break;
            float need = CUI_MIN(give, total - avail);
            total = 18;
            for (int k = 0; k < ncols; k++) {
                float g = CUI_MAX(0.0f, colw[k] - CUI_MAX(floor_w[k], 120.0f * u));
                colw[k] -= need * g / give;
                total += colw[k];
            }
        }
    }
    cui_table_column *cols = cui__frame_alloc(ui, sizeof(cui_table_column) * (size_t)ncols);
    for (int k = 0; k < ncols; k++) {
        cols[k].title = "";
        cols[k].width = CUI_PX(colw[k]);
        cols[k].align = (cui_text_align)align[k];
    }
    cui_table_opts to;
    memset(&to, 0, sizeof to);
    to.compact = true;
    to.grid = c->table_grid;
    md_block *block = NULL;
    if (raws) {
        md_line z = L[j - 1];
        block = cui__md_block_begin(c, CUI_MD_TABLE, L[i].off, z.off + z.len);
        block->rows = nrows + 1; block->cols = ncols;
        block->row = cui__frame_alloc(ui, sizeof(int) * (size_t)(nrows + 1 + ncols + (nrows + 1) * ncols));
        block->col = block->row + nrows + 1;
        block->cell = block->col + ncols;
        for (int r = 0; r <= nrows; r++) for (int k = 0; k < ncols; k++) block->cell[r * ncols + k] = k < rowc[r] ? raws[r * MD_MAX_COLS + k].off : -1;
    }
    md_head head = { raws ? raws : raw_one, c, cells, rowc[0], &hf, align, colw, block };
    to.header = md_head_cell;
    to.header_user = &head;
    to.passive = true;   /* a press on it selects its text (cui_selectable) */
    cui_table_begin_ex(ui, cui__frame_printf(ui, "table%d", c->table_seq++), cols, ncols, &to);
    for (int r = 1; r <= nrows; r++) {
        cui_table_row(ui, false);
        if (block) block->row[r] = cui__current(ui);
        for (int k = 0; k < ncols; k++) {
            cui_table_cell(ui);
            if (k < rowc[r]) md_cell_emit(c, &cells[r * ncols + k], raws ? raws[r * MD_MAX_COLS + k] : (md_line){ "", 0, 0 }, &f, b->fg, align[k], colw[k] - 16);
        }
    }
    cui_table_end(ui);
    if (block) block->node1 = ui->node_count;
    if (nat) *nat = natural;
    return j;
}

float cui__md_blocks(md_ctx *c, const md_line *L, int n, const md_box *b) {
    cui_ctx *ui = c->ui;
    float best = 0;
    if (b->depth > MD_MAX_DEPTH) {   /* too deep: the rest is text */
        md_line *keep = cui__frame_alloc(ui, sizeof(md_line) * (size_t)(n + 1));
        int k = 0;
        for (int q = 0; q < n; q++) if (!md_blank(L[q])) keep[k++] = L[q];
        if (k) best = md_paragraph(c, b, keep, k);
        return best;
    }
    int i = 0, prev = BK_NONE;
    md_line *mut = NULL;   /* L copied once an HTML block ends inside a line: that line's rest put in its place */
    while (i < n) {
        md_line Li = L[i];
        if (md_blank(Li)) {
            if (c->ed.on && cui__md_on_line(c, Li)) {   /* the caret is on it: a line of its own */
                md_space(c, md_gap_before(c, b, prev, BK_PARA, 0));
                cui__md_empty_line(c, Li, cui__md_body(c).lh);
                prev = BK_PARA;
            }
            i++;
            continue;
        }
        if (b->depth == 0 && c->blk_off && c->nblk < MD_MAX_BLOCKS) { c->blk_off[c->nblk] = Li.off; c->blk_node[c->nblk++] = ui->node_count; }
        int bytes, ind = md_indent(Li, &bytes);
        md_line T = md_skip(Li, bytes), info, content;
        float w = 0;
        char fch;
        int flen, level;
        uint8_t align[MD_MAX_COLS];
        md_marker m;
        md_def def;
        if (ind >= 4) {   /* indented code */
            int j = i, last = i;
            while (j < n && (md_blank(L[j]) || md_indent(L[j], NULL) >= 4)) { if (!md_blank(L[j])) last = j; j++; }
            md_space(c, md_gap_before(c, b, prev, BK_CODE, 0));
            md_line none = { "", 0, 0 };
            w = cui__md_code(c, L + i, last - i + 1, 4, none);
            prev = BK_CODE;
            i = last + 1;
        } else if (md_fence(T, &fch, &flen, &info)) {
            int j = i + 1;
            while (j < n && !md_fence_close(L[j], fch, flen)) j++;
            md_space(c, md_gap_before(c, b, prev, BK_CODE, 0));
            if (c->ed.on) { c->ed.open = T; if (j < n) c->ed.close = L[j]; }
            w = cui__md_code(c, L + i + 1, j - i - 1, ind, info);
            prev = BK_CODE;
            i = j < n ? j + 1 : n;
        } else if (md_atx(T, &level, &content)) {
            md_space(c, md_gap_before(c, b, prev, BK_HEADING, level));
            if (c->ed.on && cui__md_on_line(c, Li)) {
                md_line z = md_trim(T);
                int k = (int)(content.s - T.s);
                c->ed.pre = (md_line){ T.s, k, T.off };
                k += content.len;
                if (z.len > k) c->ed.post = md_skip(z, k);
                c->ed.post_line = false;
            }
            w = cui__md_heading(c, b, level, content.s, content.len, md_tail(c, Li));
            prev = BK_HEADING;
            i++;
        } else if (md_hrule(T)) {
            md_space(c, md_gap_before(c, b, prev, BK_HR, 0));
            if (c->ed.on && cui__md_on_line(c, Li)) cui__md_raw_line(c, md_trim(T), b->w);
            else {
                int part = c->ed.on ? cui__md_part(c, T.off, T.off + md_trim(T).len, -1, false) : -1;
                int r = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
                ui->nodes[r].bg = c->rule_c;
                if (part >= 0) cui__md_part_end(c, part);
            }
            prev = BK_HR;
            i++;
        } else if (T.s[0] == '>') {
            md_space(c, md_gap_before(c, b, prev, BK_QUOTE, 0));
            i = md_quote(c, b, L, n, i, &w);
            prev = BK_QUOTE;
        } else if (md_list_marker(T, &m)) {
            md_space(c, md_gap_before(c, b, prev, BK_LIST, 0));
            i = md_list(c, b, L, n, i, &w);
            prev = BK_LIST;
        } else if (c->html && cui__md_html_start(T)) {
            md_pos end;
            bool shows = cui__md_html_shows(T);
            int part = -1;
            if (c->ed.on) {
                end = cui__md_html_extent(c, L, n, i, bytes);
                int z = end.li < n ? end.li : n - 1;
                int last = end.li < n && end.col == 0 && z > i ? z - 1 : z, to = L[last].off + (last == end.li && end.col < L[last].len ? end.col : L[last].len);
                if (cui__md_on(c, T.off, to)) {   /* the caret is in it: what it was written as, whole lines */
                    md_line none = { "", 0, 0 };
                    md_space(c, md_gap_before(c, b, prev, BK_CODE, 0));
                    w = cui__md_code(c, L + i, last - i + 1, 0, none);
                    best = CUI_MAX(best, w);
                    prev = BK_CODE;
                    i = last + 1;
                    continue;
                }
                part = cui__md_part(c, T.off, to, -1, true);
            }
            if (shows) md_space(c, md_gap_before(c, b, prev, BK_HTML, 0));
            w = cui__md_html_block(c, b, L, n, i, bytes, &end);
            if (part >= 0) cui__md_part_end(c, part);
            if (shows) prev = BK_HTML;
            if (end.li < n && end.col > 0 && !md_blank(md_skip(L[end.li], end.col))) {   /* the rest of its last line: next */
                if (!mut) {
                    mut = cui__frame_alloc(ui, sizeof(md_line) * (size_t)n);
                    memcpy(mut, L, sizeof(md_line) * (size_t)n);
                    L = mut;
                }
                mut[end.li] = md_skip(L[end.li], end.col);
                i = end.li;
            } else i = end.li + (end.col > 0 ? 1 : 0);
        } else if ((level = md_table_at(c, L, n, i, align)) > 0) {
            md_space(c, md_gap_before(c, b, prev, BK_TABLE, 0));
            i = md_table(c, b, L, n, i, level, align, &w);
            prev = BK_TABLE;
        } else if (md_def_line(T, &def)) {   /* a link's shows nothing; a footnote's its text */
            if (def.note) {
                md_space(c, md_gap_before(c, b, prev, BK_NOTE, 0));
                i = md_footnote(c, b, &def, L, n, i, &w);
                prev = BK_NOTE;
            } else {
                if (c->ed.on && cui__md_on_line(c, Li)) {
                    md_space(c, md_gap_before(c, b, prev, BK_PARA, 0));
                    cui__md_raw_line(c, md_trim(T), b->w);
                    prev = BK_PARA;
                }
                i++;
            }
        } else {   /* paragraph, or a setext heading */
            int j = i + 1, setext = 0;
            while (j < n && !md_blank(L[j])) {
                if (md_indent(L[j], NULL) < 4 && (setext = md_setext(L[j])) > 0) break;
                if (md_interrupts(L[j], c->html) || md_table_at(c, L, n, j, align)) break;
                j++;
            }
            if (setext && md_open_line(c, L[j])) {   /* the underline may still be a list or a rule: wait for its line */
                md_space(c, md_gap_before(c, b, prev, BK_PARA, 0));
                w = md_paragraph(c, b, L + i, j - i);
                prev = BK_PARA;
                i = j + 1;
            } else if (setext) {
                int len;
                const char *s = cui__md_join(c, L + i, j - i, &len);
                if (c->ed.on && cui__md_on(c, Li.off, L[j].off + L[j].len)) { c->ed.post = md_trim(L[j]); c->ed.post_line = true; }
                md_space(c, md_gap_before(c, b, prev, BK_HEADING, setext));
                w = cui__md_heading(c, b, setext, s, len, false);
                prev = BK_HEADING;
                i = j + 1;
            } else {
                const char *src, *alt;
                int slen, alen;
                md_space(c, md_gap_before(c, b, prev, BK_PARA, 0));
                bool pic = c->image && j - i == 1 && md_lone_image(L[i], &src, &slen, &alt, &alen);
                if (pic) {
                    bool on = c->ed.on && cui__md_on_line(c, Li);   /* the caret is on it: what it was written as, above it */
                    int part = -1;
                    if (on) { md_paragraph(c, b, L + i, 1); md_space(c, 4 * c->u); }
                    else if (c->ed.on) part = cui__md_part(c, T.off, T.off + md_trim(T).len, -1, false);
                    pic = cui__md_picture_box(c, b, src, slen, alt, alen, b->w);   /* the app's picture, else its alt text */
                    if (part >= 0) { cui__md_part_end(c, part); if (!pic) c->ed.npart--; }
                    pic |= on;
                }
                if (!pic && c->html) pic = cui__md_html_picture(c, b, L + i, j - i);
                w = pic ? b->w : md_paragraph(c, b, L + i, j - i);
                prev = BK_PARA;
                i = j;
            }
        }
        best = CUI_MAX(best, w);
    }
    return best;
}

/* ------------------------------------------------------------------------ */
/* Public                                                                   */
/* ------------------------------------------------------------------------ */

cui_markdown_result cui_markdown_ex(cui_ctx *ui, const char *id_str, const char *text, const cui_markdown_opts *o) {
    cui_markdown_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_markdown_result res;
    memset(&res, 0, sizeof res);
    res.task_offset = -1;
    if (!text) text = "";
    if (!id_str) id_str = "markdown";
    int len = o->length > 0 ? o->length : (int)strlen(text);
    cui_id id = cui_make_id(ui, id_str);

    md_ctx c;
    memset(&c, 0, sizeof c);
    c.ui = ui; c.id = id; c.res = &res;
    if (o->edit) text = cui__md_edit_open(&c, text, &len, o->edit);   /* (with the composition in it) */
    c.src = text; c.len = len;
    c.streaming = o->streaming; c.compact = o->compact; c.fit = o->fit_content;
    c.code_spans = o->code_spans; c.code_spans_user = o->code_spans_user;
    c.code_block = o->code_block; c.code_block_user = o->code_block_user;
    c.image = o->image; c.image_user = o->image_user;
    c.inline_image = o->inline_image; c.inline_image_user = o->inline_image_user;
    c.html = o->html; c.html_scan = MD_HTML_SCAN;
    c.tags = o->inline_html; c.tasks_fixed = o->tasks_read_only; c.table_grid = o->table_grid;
    c.code_link = o->code_link; c.code_link_user = o->code_link_user;
    md_collect_defs(&c, text, len);
    if (o->definitions) md_collect_defs(&c, o->definitions, o->definitions_length > 0 ? o->definitions_length : (int)strlen(o->definitions));
    c.body = o->size > 0 ? o->size : ui->theme.text_body;
    c.u = c.body / 13.0f;
    c.content_end = len;
    while (c.content_end > 0 && md_ws((unsigned char)text[c.content_end - 1])) c.content_end--;
    c.custom_color = cui__color_set(o->color);
    if (c.custom_color) {
        c.fg = cui_color_of(ui, o->color);
        c.fg2 = cui_alpha(c.fg, 0.78f);
        c.link_c = c.fg;
        c.code_bg = cui_alpha(c.fg, 0.14f);
        c.marker_c = cui_alpha(c.fg, 0.7f);
        c.rule_c = cui_alpha(c.fg, 0.22f);
        c.rail_c = cui_alpha(c.fg, 0.35f);
    } else {
        c.fg = CUI_C(ui, FOREGROUND);
        c.fg2 = CUI_C(ui, TEXT_SECONDARY);
        c.link_c = cui_mix(CUI_C(ui, ACCENT_STRONG), CUI_C(ui, FOREGROUND), ui->accent == CUI_ACCENT_NEUTRAL ? 1.0f : 0.0f);
        c.code_bg = CUI_C(ui, ACTIVE);
        c.marker_c = CUI_C(ui, TEXT_SECONDARY);
        c.rule_c = CUI_C(ui, BORDER);
        c.rail_c = cui_mix(CUI_C(ui, BORDER), CUI_C(ui, BORDER_STRONG), 0.45f);
    }
    if (ui->theme.code.inline_bg.a) c.code_bg = ui->theme.code.inline_bg;   /* the theme's (cui_code_look), with either color */

    /* wrap at the width of the latest layout (exact when the width is fixed) */
    float W;
    cui_rect pr = cui__prev_rect(ui, id);
    if (o->width.kind == CUI_SIZE_FIXED) W = o->width.value;
    else if (cui__has_prev_rect(ui, id) && pr.w > 0) W = pr.w;
    else {   /* new: the width inside the nearest box around it that was laid out (a chat's column), not a guess, so a reply
              * that comes in whole is not set on one line first and wrapped a frame later; once more at its own width after */
        W = CUI_MIN(ui->vw, 640.0f);
        for (int a = cui__current(ui); a >= 0; a = ui->nodes[a].parent) {
            const cui_node *an = &ui->nodes[a];
            if (!an->id || !cui__has_prev_rect(ui, an->id)) continue;
            cui_rect ar = cui__prev_rect(ui, an->id);
            float in = ar.w - an->pad[1] - an->pad[3];
            if (an->max_w > 0 && in > an->max_w) in = an->max_w;
            if (in > 0) W = in;
            break;
        }
        ui->animating = true;
    }
    res.height = pr.h;

    int root = cui__node_new(ui, id);
    cui_node *rn = &ui->nodes[root];
    if (c.fit) { rn->w = CUI_FIT; rn->self_align = CUI__ALIGN_NOSTRETCH; }
    else rn->w = o->width.kind != CUI_SIZE_FIT ? o->width : CUI_FILL;
    md_root_paint *rp = cui__frame_alloc(ui, sizeof *rp);
    memset(rp, 0, sizeof *rp);
    rp->w = W;
    rp->id = id;
    if (cui__state_lazy(ui, id ^ MD_BLOCKS_STATE, sizeof(md_blocks_state), false)) {   /* asked for: noted as built */
        c.blk_off = cui__frame_alloc(ui, sizeof(int) * MD_MAX_BLOCKS);
        c.blk_node = cui__frame_alloc(ui, sizeof(int) * MD_MAX_BLOCKS);
    }
    rn->paint = md_paint_root;
    rn->paint_data = rp;
    cui__open(ui, root);
    cui_push_id(ui, id_str);

    int nlines = 1;
    for (int k = 0; k < len; k++) nlines += text[k] == '\n';   /* (vectorized as it is) */
    md_line *lines = cui__frame_alloc(ui, sizeof(md_line) * (size_t)nlines);
    int n = 0, st = 0;
    for (int k = 0; k <= len; k++) {
        /* (memchr: an answer with a long code block is hundreds of KB, gone through each frame it is near the view) */
        const char *nl = k < len ? memchr(text + k, '\n', (size_t)(len - k)) : NULL;
        k = nl ? (int)(nl - text) : len;
        int e = k;
        if (e > st && text[e - 1] == '\r') e--;
        if (!(k == len && st == len && n > 0 && !c.ed.on)) { lines[n].s = text + st; lines[n].len = e - st; lines[n].off = st; n++; }
        st = k + 1;
    }
    md_box box = { W, 0, false, c.fg };
    float natural = cui__md_blocks(&c, lines, len > 0 || c.ed.on ? n : 0, &box);
    if (c.ed.on) cui__md_edit_close(&c, root, o->edit);
    rp->nblk = c.nblk;
    rp->blk_off = c.blk_off;
    rp->blk_node = c.blk_node;

    cui_pop_id(ui);
    cui__close(ui);
    if (c.fit) ui->nodes[root].pref_hint = CUI_MAX(1.0f, CUI_MIN(natural, 1e6f));
    ui->last_id = id;
    return res;
}

bool cui_markdown_apply_task(char *text, const cui_markdown_result *r) {
    if (!text || !r || r->task_offset < 1) return false;
    int off = r->task_offset;
    for (int k = 0; k <= off; k++) if (!text[k]) return false;   /* past the end */
    if (text[off - 1] != '[' || text[off + 1] != ']') return false;
    if (text[off] != ' ' && text[off] != 'x' && text[off] != 'X') return false;
    text[off] = r->task_checked ? 'x' : ' ';
    return true;
}
