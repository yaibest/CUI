/* Context, memory, identity, state, input and the frame loop. */
#include "cui_internal.h"

#include <time.h>

/* ------------------------------------------------------------------------ */
/* Memory                                                                   */
/* ------------------------------------------------------------------------ */

static void *cui__default_alloc(size_t size, void *user) { (void)user; return malloc(size); }
static void *cui__default_realloc(void *p, size_t size, void *user) { (void)user; return realloc(p, size); }
static void cui__default_free(void *p, void *user) { (void)user; free(p); }

void *cui__alloc(cui_ctx *ui, size_t size) {
    void *p = ui->alloc.alloc(size, ui->alloc.user);
    if (!p && size) { fprintf(stderr, "cui: out of memory\n"); abort(); }
    return p;
}
void *cui__realloc(cui_ctx *ui, void *p, size_t size) {
    void *np = ui->alloc.realloc(p, size, ui->alloc.user);
    if (!np && size) { fprintf(stderr, "cui: out of memory\n"); abort(); }
    return np;
}
void cui__free(cui_ctx *ui, void *p) { if (p) ui->alloc.free(p, ui->alloc.user); }

/* Frame arena: a main block that grows between frames, plus overflow blocks
 * for the current frame so pointers handed out stay valid. */
void *cui__frame_alloc(cui_ctx *ui, size_t size) {
    if (size > SIZE_MAX - 15) return NULL;
    size = (size + 15) & ~(size_t)15;
    if (size > SIZE_MAX - ui->arena_used) return NULL;
    size_t demand = ui->arena_used + size;
    if (demand <= ui->arena_cap) {
        void *p = ui->arena + ui->arena_used;
        ui->arena_used = demand;
        memset(p, 0, size);
        return p;
    }
    /* overflow block, freed at next frame; arena grows for next frame */
    if (size > SIZE_MAX - 32) return NULL;
    struct cui_arena_block *b = cui__alloc(ui, 32 + size);
    b->next = ui->arena_overflow;
    ui->arena_overflow = b;
    ui->arena_used = demand;  /* remember the demand so the arena grows */
    void *p = (void *)(((uintptr_t)b + sizeof(*b) + 15) & ~(uintptr_t)15);
    memset(p, 0, size);
    return p;
}

/* Per-frame buffers grow to the biggest frame. A page that needed a lot (a long
 * table, a big chart) would otherwise keep them big after it is gone: every 600
 * frames, a buffer more than four times what any of those frames used shrinks
 * to twice that. Done at the start of a frame, when last frame's draw data has
 * been rendered and nothing points into these buffers. */
#define CUI__TRIM_FRAMES 600
static void *cui__trim(cui_ctx *ui, void *p, int *cap, int peak, size_t elem) {
    int want = CUI_MAX(peak * 2, (int)(16384 / elem));
    if (*cap <= want * 2 || (size_t)*cap * elem < 65536) return p;
    void *np = cui__realloc(ui, p, (size_t)want * elem);
    *cap = want;
    return np;
}
static void cui__trim_buffers(cui_ctx *ui) {
    ui->peak_vtx = CUI_MAX(ui->peak_vtx, ui->dl.vtx_count);
    ui->peak_idx = CUI_MAX(ui->peak_idx, ui->dl.idx_count);
    ui->peak_cmd = CUI_MAX(ui->peak_cmd, ui->dl.cmd_count);
    ui->peak_nodes = CUI_MAX(ui->peak_nodes, ui->node_count);
    ui->peak_arena = CUI_MAX(ui->peak_arena, ui->arena_used);
    if (ui->frame - ui->peak_since < CUI__TRIM_FRAMES) return;
    ui->dl.vtx = cui__trim(ui, ui->dl.vtx, &ui->dl.vtx_cap, ui->peak_vtx, sizeof *ui->dl.vtx);
    ui->dl.idx = cui__trim(ui, ui->dl.idx, &ui->dl.idx_cap, ui->peak_idx, sizeof *ui->dl.idx);
    ui->dl.cmd = cui__trim(ui, ui->dl.cmd, &ui->dl.cmd_cap, ui->peak_cmd, sizeof *ui->dl.cmd);
    ui->nodes = cui__trim(ui, ui->nodes, &ui->node_cap, ui->peak_nodes, sizeof *ui->nodes);
    if (ui->arena_cap > 65536 && ui->peak_arena <= (ui->arena_cap - 1) / 4 && !ui->arena_overflow) {
        size_t cap = 1 << 16;
        while (cap < ui->peak_arena * 2) cap *= 2;
        cui__free(ui, ui->arena);
        ui->arena = cui__alloc(ui, cap);
        ui->arena_cap = cap;
    }
    ui->peak_vtx = ui->peak_idx = ui->peak_cmd = ui->peak_nodes = 0;
    ui->peak_arena = 0;
    ui->peak_since = ui->frame;
}

static void cui__frame_arena_reset(cui_ctx *ui) {
    size_t demand = ui->arena_used;
    while (ui->arena_overflow) {
        struct cui_arena_block *n = ui->arena_overflow->next;
        cui__free(ui, ui->arena_overflow);
        ui->arena_overflow = n;
    }
    if (demand > ui->arena_cap) {
        size_t cap = ui->arena_cap ? ui->arena_cap : 1 << 16;
        while (cap < demand && cap <= SIZE_MAX / 2) cap *= 2;
        if (cap < demand) cap = demand;  /* the next power of two would not fit */
        cui__free(ui, ui->arena);
        ui->arena = cui__alloc(ui, cap);
        ui->arena_cap = cap;
    }
    ui->arena_used = 0;
}

char *cui__frame_strdup(cui_ctx *ui, const char *s, int len) {
    if (!s) return NULL;
    size_t n = len < 0 ? strlen(s) : (size_t)len;
    char *d = cui__frame_alloc(ui, n + 1);
    if (!d) return NULL;
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

void *cui_frame_alloc(cui_ctx *ui, size_t size) {
    if (!ui || size == 0) return NULL;
    return cui__frame_alloc(ui, size);
}

char *cui_frame_strdup(cui_ctx *ui, const char *s) {
    if (!ui || !s) return NULL;
    return cui__frame_strdup(ui, s, -1);
}

char *cui__frame_vprintf(cui_ctx *ui, const char *fmt, va_list ap) {
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap2);
    va_end(ap2);
    if (n < 0) n = 0;
    char *d = cui__frame_alloc(ui, (size_t)n + 1);
    vsnprintf(d, (size_t)n + 1, fmt, ap);
    return d;
}

char *cui__frame_printf(cui_ctx *ui, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char *s = cui__frame_vprintf(ui, fmt, ap);
    va_end(ap);
    return s;
}

/* ------------------------------------------------------------------------ */
/* UTF-8                                                                    */
/* ------------------------------------------------------------------------ */

int cui__utf8_decode(const char *s, int len, uint32_t *cp) {
    const unsigned char *u = (const unsigned char *)s;
    if (len <= 0) { *cp = 0; return 1; }
    if (u[0] < 0x80) { *cp = u[0]; return 1; }
    if ((u[0] & 0xE0) == 0xC0 && len >= 2 && (u[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x1F) << 6) | (u[1] & 0x3F);
        return 2;
    }
    if ((u[0] & 0xF0) == 0xE0 && len >= 3 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x0F) << 12) | ((uint32_t)(u[1] & 0x3F) << 6) | (u[2] & 0x3F);
        return 3;
    }
    if ((u[0] & 0xF8) == 0xF0 && len >= 4 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x07) << 18) | ((uint32_t)(u[1] & 0x3F) << 12) |
              ((uint32_t)(u[2] & 0x3F) << 6) | (u[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

int cui__utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80) { out[0] = (char)cp; return 1; }
    if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F)); return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int cui__utf8_prev(const char *s, int pos) {
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80) pos--;
    return pos;
}

int cui__utf8_next(const char *s, int len, int pos) {
    if (pos >= len) return len;
    pos++;
    while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

/** The length of the first len bytes of s cut to at most max bytes, ending before a
 * character that would not fit whole. s must hold more than max bytes when len > max. */
int cui__utf8_cut(const char *s, int len, int max) {
    if (len <= max) return len;
    int n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return n;
}

int cui__display_len(const char *label) {
    if (!label) return 0;
    const char *p = strstr(label, "##");
    return p ? (int)(p - label) : (int)strlen(label);
}

bool cui__contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) return true;
    size_t nl = strlen(needle);
    for (; *hay; hay++) {
        size_t k = 0;
        while (k < nl && hay[k] && cui__ascii_lower((unsigned char)hay[k]) == cui__ascii_lower((unsigned char)needle[k])) k++;
        if (k == nl) return true;
    }
    return false;
}

/* ------------------------------------------------------------------------ */
/* Hashing (FNV-1a with a final avalanche)                                  */
/* ------------------------------------------------------------------------ */

uint32_t cui__hash(const void *data, size_t len, uint32_t seed) {
    const unsigned char *p = data;
    uint32_t h = 2166136261u ^ seed;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 16777619u; }
    h ^= h >> 16; h *= 0x7feb352d; h ^= h >> 15; h *= 0x846ca68b; h ^= h >> 16;
    return h ? h : 1;
}

uint32_t cui__hash_str(const char *s, uint32_t seed) {
    return cui__hash(s, s ? strlen(s) : 0, seed);
}

/* ------------------------------------------------------------------------ */
/* Context                                                                  */
/* ------------------------------------------------------------------------ */

cui_ctx *cui_create(const cui_ctx_desc *desc) {
    cui_ctx_desc d;
    memset(&d, 0, sizeof d);
    if (desc) d = *desc;
    cui_allocator a = d.allocator;
    if (!a.alloc) { a.alloc = cui__default_alloc; a.realloc = cui__default_realloc; a.free = cui__default_free; a.user = NULL; }
    cui_ctx *ui = a.alloc(sizeof(cui_ctx), a.user);
    if (!ui) return NULL;
    memset(ui, 0, sizeof *ui);
    ui->alloc = a;
    ui->renderer = d.renderer;
    ui->direction = d.direction;
    ui->vw = 800; ui->vh = 600; ui->scale = 1; ui->zoom = ui->zoom_next = 1;
    ui->bucket_count = 1024;
    ui->state_buckets = cui__alloc(ui, sizeof(int) * (size_t)ui->bucket_count);
    for (int i = 0; i < ui->bucket_count; i++) ui->state_buckets[i] = -1;
    ui->state_free = -1;
    ui->window_focused = ui->window_visible = true;
    ui->wakeup = -1;
    ui->settle_frames = 2;
    ui->toast_next_handle = 1;
    cui__theme_init(ui, d.theme, d.accent);
    cui__fonts_init(ui, !d.no_default_fonts);
    if (d.load_system_cjk) cui_font_add_system_fallback(ui);
    return ui;
}

void cui_destroy(cui_ctx *ui) {
    if (!ui) return;
    cui__free(ui, ui->ime.doc);
    ui->ime.doc = NULL; ui->ime.doc_cap = 0;
    if (ui->emoji_hook) ui->emoji_hook(ui, 2);
    cui__fonts_shutdown(ui);
    for (int i = 0; i < ui->state_count; i++) {
        if (ui->states[i].dtor && ui->states[i].data) ui->states[i].dtor(ui, ui->states[i].data);
        cui__free(ui, ui->states[i].data);
    }
    cui__free(ui, ui->states);
    cui__free(ui, ui->drop_buf);
    cui__free(ui, ui->state_buckets);
    cui__free(ui, ui->nodes);
    cui__free(ui, ui->float_roots);
    cui__free(ui, ui->hits);
    cui__free(ui, ui->prev_hits);
    cui__free(ui, ui->focus_order);
    cui__free(ui, ui->prev_focus_order);
    cui__free(ui, ui->focus_scope_stack);
    cui__free(ui, ui->dl.vtx);
    cui__free(ui, ui->dl.idx);
    cui__free(ui, ui->dl.cmd);
    ui->arena_used = 0;
    cui__frame_arena_reset(ui);
    cui__free(ui, ui->arena);
    cui_allocator a = ui->alloc;
    a.free(ui, a.user);
}

void cui_set_renderer(cui_ctx *ui, const cui_renderer_iface *r) {
    if (ui->emoji_hook) ui->emoji_hook(ui, 1);   /* its texture was made by the old renderer */
    if (ui->atlas_tex && ui->renderer.texture_destroy) ui->renderer.texture_destroy(ui->renderer.user, ui->atlas_tex);
    ui->atlas_tex = 0;
    if (r) ui->renderer = *r; else memset(&ui->renderer, 0, sizeof ui->renderer);
    ui->atlas_dirty = true;
    ui->dirty_x0 = 0; ui->dirty_y0 = 0; ui->dirty_x1 = ui->atlas_w; ui->dirty_y1 = ui->atlas_h;
}

void cui_set_platform(cui_ctx *ui, const cui_platform_iface *p) {
    if (p) ui->platform = *p; else memset(&ui->platform, 0, sizeof ui->platform);
}

void cui_set_clipboard_text(cui_ctx *ui, const char *text) {
    if (text && ui->platform.set_clipboard) ui->platform.set_clipboard(ui->platform.user, text);
}

const char *cui_get_clipboard_text(cui_ctx *ui) {
    const char *s = ui->platform.get_clipboard ? ui->platform.get_clipboard(ui->platform.user) : NULL;
    return s ? s : "";
}

void cui_set_viewport(cui_ctx *ui, float w, float h, float scale) {
    if (scale <= 0) scale = 1;
    if (ui->zoom_next != ui->zoom) {   /* a new zoom: the pointer stays over the same pixel */
        float k = ui->zoom / ui->zoom_next;
        if (ui->mouse_inside) { ui->mx *= k; ui->my *= k; }
        ui->zoom = ui->zoom_next;
    }
    w /= ui->zoom; h /= ui->zoom; scale *= ui->zoom;   /* fewer points, each more pixels */
    if (w != ui->vw || h != ui->vh || scale != ui->scale) ui->settle_frames = CUI_MAX(ui->settle_frames, 2);
    ui->vw = w; ui->vh = h; ui->scale = scale;
}
void cui_set_zoom(cui_ctx *ui, float zoom) {
    zoom = CUI_CLAMP(zoom, CUI_ZOOM_MIN, CUI_ZOOM_MAX);
    if (zoom == ui->zoom_next) return;
    ui->zoom_next = zoom;
    cui_request_redraw(ui);
}
float cui_zoom(cui_ctx *ui) { return ui->zoom_next; }
cui_vec2 cui_viewport_size(cui_ctx *ui) { cui_vec2 v = { ui->vw, ui->vh }; return v; }
float cui_dpi_scale(cui_ctx *ui) { return ui->scale; }
double cui_time(cui_ctx *ui) { return ui->time; }
float cui_delta_time(cui_ctx *ui) { return ui->dt; }
uint64_t cui_frame_count(cui_ctx *ui) { return ui->frame; }
void cui_request_redraw(cui_ctx *ui) { ui->animating = true; }
bool cui_needs_redraw(cui_ctx *ui) { return ui->animating || ui->settle_frames > 0; }
float cui_next_wakeup(cui_ctx *ui) { return ui->wakeup; }
cui_cursor cui_get_cursor(cui_ctx *ui) { return ui->cursor; }

static void cui__wake_in(cui_ctx *ui, float seconds) {
    if (seconds < 0) seconds = 0;
    if (ui->wakeup < 0 || seconds < ui->wakeup) ui->wakeup = seconds;
}

/* ------------------------------------------------------------------------ */
/* State store                                                              */
/* ------------------------------------------------------------------------ */

static void cui__state_rehash(cui_ctx *ui, int nb) {
    cui__free(ui, ui->state_buckets);
    ui->bucket_count = nb;
    ui->state_buckets = cui__alloc(ui, sizeof(int) * (size_t)nb);
    for (int i = 0; i < nb; i++) ui->state_buckets[i] = -1;
    for (int i = 0; i < ui->state_count; i++) {
        cui_state_entry *e = &ui->states[i];
        if (!e->id) continue;
        int b = (int)(e->id & (uint32_t)(nb - 1));
        e->next = ui->state_buckets[b];
        ui->state_buckets[b] = i;
    }
}

static cui_state_entry *cui__state_find(cui_ctx *ui, cui_id id) {
    int b = (int)(id & (uint32_t)(ui->bucket_count - 1));
    for (int i = ui->state_buckets[b]; i >= 0; i = ui->states[i].next)
        if (ui->states[i].id == id) return &ui->states[i];
    return NULL;
}

cui_state_entry *cui__state_entry(cui_ctx *ui, cui_id id) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (e) { e->last_frame = ui->frame; return e; }
    int idx;
    if (ui->state_free >= 0) {
        idx = ui->state_free;
        ui->state_free = ui->states[idx].next;
    } else {
        CUI__GROW(ui, ui->states, ui->state_count, ui->state_cap, 1);
        idx = ui->state_count++;
        memset(&ui->states[idx], 0, sizeof ui->states[idx]);   /* the rehash below reads every slot up to the count */
        if (ui->state_count > ui->bucket_count) cui__state_rehash(ui, ui->bucket_count * 2);
    }
    e = &ui->states[idx];
    memset(e, 0, sizeof *e);
    e->id = id;
    e->last_frame = ui->frame;
    int b = (int)(id & (uint32_t)(ui->bucket_count - 1));
    e->next = ui->state_buckets[b];
    ui->state_buckets[b] = idx;
    return e;
}

/* The state of id when it has some or want is true, else NULL: for components
 * whose state is all rest values until touched (a button in a long list). */
void *cui__state_lazy(cui_ctx *ui, cui_id id, size_t size, bool want) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (!want && (!e || !e->data || e->size < size)) return NULL;
    return cui_state(ui, id, size);
}

/* A 0..1 fade toward on, kept in state only while it is above zero, so rows that
 * scroll past without being hovered cost no allocation. */
float cui__hover_fade(cui_ctx *ui, cui_id id, bool on, float duration) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (!on && (!e || !e->data || e->size < sizeof(float) || *(float *)e->data <= 0.0f)) return 0.0f;
    float *v = cui_state(ui, id, sizeof(float));
    cui__tween(ui, v, on ? 1.0f : 0.0f, duration);
    return *v;
}

/* Bytes that grow to `size` and keep what they held: for buffers whose size varies. */
void *cui__state_buf(cui_ctx *ui, cui_id id, size_t size) {
    cui_state_entry *e = cui__state_entry(ui, id);
    if (e->size < size) {
        e->data = cui__realloc(ui, e->data, size);
        memset((char *)e->data + e->size, 0, size - e->size);
        e->size = size;
    }
    return e->data;
}

/** Give an entry's data, with its destructor, to an entry that nothing asks for, and answer the emptied one.
 * It is freed at the next collection, so a component that still holds it in this frame can go on. */
static cui_state_entry *cui__state_retire(cui_ctx *ui, cui_id id) {
    const cui_state_entry old = *cui__state_find(ui, id);
    cui_id spare = cui__hash(&old.data, sizeof old.data, id);
    while (!spare || cui__state_find(ui, spare)) spare++;
    cui_state_entry *e = cui__state_entry(ui, spare);
    e->data = old.data; e->size = old.size; e->dtor = old.dtor;
    e->last_frame = 0;
    e = cui__state_find(ui, id);   /* the new entry may have moved it */
    e->data = NULL; e->size = 0; e->dtor = NULL;
    return e;
}

/* A request at another size comes from another component that reuses the id:
 * reading the old bytes as its struct corrupts memory, so it starts from zero. */
void *cui_state(cui_ctx *ui, cui_id id, size_t size) {
    cui_state_entry *e = cui__state_entry(ui, id);
    if (e->data && e->size != size) e = cui__state_retire(ui, id);
    if (e->size < size) {
        e->data = cui__realloc(ui, e->data, size);
        memset((char *)e->data + e->size, 0, size - e->size);
        e->size = size;
    }
    return e->data;
}

void cui__state_set_dtor(cui_ctx *ui, cui_id id, void (*dtor)(cui_ctx *ui, void *data)) {
    cui__state_entry(ui, id)->dtor = dtor;
}
void cui_state_on_free(cui_ctx *ui, cui_id id, void (*fn)(cui_ctx *ui, void *data)) { if (ui) cui__state_set_dtor(ui, id, fn); }

cui_rect cui__prev_rect(cui_ctx *ui, cui_id id) {
    cui_state_entry *e = cui__state_find(ui, id);
    if (e && e->has_rect) return e->rect;
    cui_rect r = { 0, 0, 0, 0 };
    return r;
}

bool cui__prev_rtl(cui_ctx *ui, cui_id id) {
    cui_state_entry *e = cui__state_find(ui, id);
    return e && e->has_rect && e->rtl;
}

bool cui__has_prev_rect(cui_ctx *ui, cui_id id) {
    cui_state_entry *e = cui__state_find(ui, id);
    return e && e->has_rect;
}

static void cui__state_gc(cui_ctx *ui) {
    /* drop state not touched for a while (about 5 seconds at 60 fps) */
    if (ui->frame % 60) return;
    for (int i = 0; i < ui->state_count; i++) {
        cui_state_entry *e = &ui->states[i];
        /* an entry with only last frame's rectangle is needed for a frame or two; state
         * someone keeps (data) stays for about five seconds unused */
        uint64_t keep = (e->data || e->dtor) ? 300 : 30;
        if (!e->id || ui->frame - e->last_frame < keep) continue;
        int b = (int)(e->id & (uint32_t)(ui->bucket_count - 1));
        int *link = &ui->state_buckets[b];
        while (*link >= 0 && *link != i) link = &ui->states[*link].next;
        if (*link == i) *link = e->next;
        if (e->dtor && e->data) e->dtor(ui, e->data);
        cui__free(ui, e->data);
        memset(e, 0, sizeof *e);
        e->next = ui->state_free;
        ui->state_free = i;
    }
    /* after a burst (a long list scrolled through) most slots are free: pack the
     * live ones so the table shrinks back; their data does not move */
    int live = 0;
    for (int i = 0; i < ui->state_count; i++) live += ui->states[i].id != 0;
    if (ui->state_count > 2048 && live * 4 < ui->state_count) {
        int cap = CUI_MAX(live * 2, 256);
        cui_state_entry *ns = cui__alloc(ui, sizeof *ns * (size_t)cap);
        int n = 0;
        for (int i = 0; i < ui->state_count; i++) if (ui->states[i].id) ns[n++] = ui->states[i];
        cui__free(ui, ui->states);
        ui->states = ns; ui->state_count = n; ui->state_cap = cap; ui->state_free = -1;
        int nb = 1024;
        while (nb < n) nb *= 2;
        cui__state_rehash(ui, nb);
    }
}

/* ------------------------------------------------------------------------ */
/* Identity                                                                 */
/* ------------------------------------------------------------------------ */

/** The seed of the id scope that was current while the ID stack was depth entries deep. */
static cui_id cui__seed_at(cui_ctx *ui, int depth) { return depth > 0 ? ui->id_stack[depth - 1] : 0x9E3779B9u; }
static cui_id cui__seed(cui_ctx *ui) { return cui__seed_at(ui, ui->id_depth); }

cui_id cui_make_id(cui_ctx *ui, const char *str) { return cui__make_id_at(ui, str, ui->id_depth); }

/** The id cui_make_id gave str while the ID stack was depth entries deep. depth is at most
 * the current depth. */
cui_id cui__make_id_at(cui_ctx *ui, const char *str, int depth) {
    const char *keep = str ? strstr(str, "###") : NULL;   /* "Label###id": the id ignores the visible part */
    return cui__hash_str(keep ? keep : str, cui__seed_at(ui, depth));
}

/* Past the stack's capacity a push is only counted: ids keep the deepest seed until its pop. */
static void cui__push_id_value(cui_ctx *ui, cui_id id) {
    if (ui->id_depth < CUI_ID_STACK) { ui->auto_counter[ui->id_depth] = 0; ui->id_stack[ui->id_depth++] = id; }
    else ui->id_overflow++;
}

void cui_push_id(cui_ctx *ui, const char *str) { cui__push_id_value(ui, cui_make_id(ui, str)); }
void cui_push_id_int(cui_ctx *ui, int v) { cui__push_id_value(ui, cui__hash(&v, sizeof v, cui__seed(ui))); }

void cui_pop_id(cui_ctx *ui) {
    if (ui->id_overflow > 0) ui->id_overflow--;
    else if (ui->id_depth > 0) ui->id_depth--;
}

cui_id cui_id_scope_now(cui_ctx *ui) { return cui__seed(ui); }
void cui_push_id_scope(cui_ctx *ui, cui_id scope) { cui__push_id_value(ui, scope); }

cui_id cui_last_id(cui_ctx *ui) { return ui->last_id; }
cui_rect cui_last_rect(cui_ctx *ui) { return cui__prev_rect(ui, ui->last_id); }
cui_rect cui_get_rect(cui_ctx *ui, cui_id id) { return cui__prev_rect(ui, id); }
bool cui_last_hovered(cui_ctx *ui) { return ui->last_id && ui->hot == ui->last_id; }

bool cui_is_disabled(cui_ctx *ui) { return ui->disabled_depth > 0; }
void cui_push_disabled(cui_ctx *ui, bool d) {
    if (ui->disabled_n < CUI_COUNTOF(ui->disabled_stack)) {
        ui->disabled_stack[ui->disabled_n++] = d;
        if (d) ui->disabled_depth++;
    } else ui->disabled_overflow++;   /* the scope around it holds until the matching pop */
}
void cui_pop_disabled(cui_ctx *ui) {
    if (ui->disabled_overflow > 0) ui->disabled_overflow--;
    else if (ui->disabled_n > 0 && ui->disabled_stack[--ui->disabled_n]) ui->disabled_depth--;
}
void cui_set_click_on_press(cui_ctx *ui, bool enabled) { ui->click_on_press = enabled; }
bool cui_is_click_on_press(cui_ctx *ui) {
    return ui->click_on_press_n > 0 ? ui->click_on_press_stack[ui->click_on_press_n - 1] : ui->click_on_press;
}
void cui_push_click_on_press(cui_ctx *ui, bool enabled) {
    if (ui->click_on_press_n < CUI_COUNTOF(ui->click_on_press_stack)) ui->click_on_press_stack[ui->click_on_press_n++] = enabled;
    else ui->click_on_press_overflow++;
}
void cui_pop_click_on_press(cui_ctx *ui) {
    if (ui->click_on_press_overflow > 0) ui->click_on_press_overflow--;
    else if (ui->click_on_press_n > 0) ui->click_on_press_n--;
}

/* ------------------------------------------------------------------------ */
/* Input                                                                    */
/* ------------------------------------------------------------------------ */

static void cui__poke(cui_ctx *ui) { ui->settle_frames = CUI_MAX(ui->settle_frames, 2); ui->input_this_frame = true; }

void cui_set_input_hook(cui_ctx *ui, cui_input_hook_fn hook, void *user) {
    ui->component_input.capture = hook;
    ui->component_input.user = hook ? user : NULL;
}
static bool cui__input_handled(cui_ctx *ui, const cui_input_event *event) {
    if (!ui->component_input.capture || !ui->component_input.capture(ui, event, ui->component_input.user)) return false;
    cui__poke(ui);
    return true;
}

/** After a release the pointer waits where the button went up until a frame has seen that, or the frame
 * would look for the click, the drop or the slider where the pointer went next. */
static bool cui__pointer_waits(cui_ctx *ui, float x, float y, bool inside) {
    bool waits = ui->mouse_next.waits;
    if (x != ui->mx || y != ui->my || inside != ui->mouse_inside)
        for (int i = 0; i < 3; i++) waits |= ui->mreleased[i] || ui->mrelease_next[i];
    if (waits) { ui->mouse_next.x = x; ui->mouse_next.y = y; ui->mouse_next.inside = inside; ui->mouse_next.waits = true; }
    return waits;
}

void cui_input_mouse_move(cui_ctx *ui, float x, float y) {
    x /= ui->zoom; y /= ui->zoom;
    const cui_input_event event = { .kind = CUI_INPUT_MOUSE_MOVE, .position = {x, y} };
    if (cui__input_handled(ui, &event)) return;
    if (x != ui->mx || y != ui->my || !ui->mouse_inside) cui__poke(ui);
    if (cui__pointer_waits(ui, x, y, true)) return;
    ui->mx = x; ui->my = y; ui->mouse_inside = true;
}

/** Move a pointer that left the window away from everything. While a button is held, and on the
 * frame it is released, the pointer stays where it was: what it drags must not jump. */
static void cui__pointer_away(cui_ctx *ui) {
    if (ui->mouse_inside) return;
    for (int i = 0; i < 3; i++) if (ui->mdown[i] || ui->mreleased[i]) return;
    ui->mx = ui->my = -1e6f;
}

void cui_input_mouse_leave(cui_ctx *ui) {
    const cui_input_event event = { .kind = CUI_INPUT_MOUSE_LEAVE };
    if (cui__input_handled(ui, &event)) return;
    ui->trackpad.held = (cui_vec2){ 0, 0 };   /* held back for what was under the pointer, not for where it comes back */
    if (ui->trackpad.phase == CUI_SCROLL_FINGERS && !ui->trackpad.decided) ui->trackpad.way = (cui_vec2){ 0, 0 };   /* nor do they count for the direction */
    cui__poke(ui);
    const bool moved = ui->mouse_next.waits;
    if (cui__pointer_waits(ui, moved ? ui->mouse_next.x : ui->mx, moved ? ui->mouse_next.y : ui->my, false)) return;
    ui->mouse_inside = false;
    cui__pointer_away(ui);
}

/** Classify pending presses against the current frame's clock, including batched clicks. */
static void cui__flush_clicks(cui_ctx *ui) {
    if (!ui->pending_clicks.count) return;
    float dx = ui->pending_clicks.first_x - ui->last_click_x;
    float dy = ui->pending_clicks.first_y - ui->last_click_y;
    if (!ui->pending_clicks.restarted && ui->time - ui->last_click_time < 0.4 && dx * dx + dy * dy < 25)
        ui->click_count += ui->pending_clicks.count;
    else ui->click_count = ui->pending_clicks.count;
    ui->last_click_time = ui->time;
    ui->last_click_x = ui->pending_clicks.last_x;
    ui->last_click_y = ui->pending_clicks.last_y;
    ui->pending_clicks.count = 0;
    ui->pending_clicks.restarted = false;
}

bool cui__pointer_outside(cui_ctx *ui) {
    cui_vec2 p = ui->building.screen_pointer ? *ui->building.screen_pointer : (cui_vec2){ ui->mx, ui->my };
    return !ui->mouse_inside || p.x < 0 || p.y < 0 || p.x >= ui->vw || p.y >= ui->vh;
}

static void cui__release_left(cui_ctx *ui) {
    ui->release_x = ui->mx; ui->release_y = ui->my;
    ui->release_away = !ui->mouse_inside;
    ui->release_outside = cui__pointer_outside(ui);
}

static void cui__mouse_button(cui_ctx *ui, cui_mouse_button b, bool down) {
    if (down && (!ui->mdown[b] || ui->mrelease_next[b])) {
        const bool tapped = ui->mrelease_next[b];
        ui->mrelease_next[b] = false;
        ui->mpressed[b] = true;
        if (b == CUI_MOUSE_LEFT) {
            ui->press_x = ui->mx; ui->press_y = ui->my;
            if (!ui->pending_clicks.count) {
                ui->pending_clicks.first_x = ui->mx;
                ui->pending_clicks.first_y = ui->my;
            } else {
                float dx = ui->mx - ui->pending_clicks.last_x, dy = ui->my - ui->pending_clicks.last_y;
                if (dx * dx + dy * dy >= 25) {
                    ui->pending_clicks.count = 0;
                    ui->pending_clicks.restarted = true;
                }
            }
            if (tapped && ui->pending_clicks.count) ui->mreleased[b] = true;   /* a tap here just before is a click of its own */
            ui->pending_clicks.count++;
            ui->pending_clicks.last_x = ui->mx;
            ui->pending_clicks.last_y = ui->my;
            if (ui->in_frame) cui__flush_clicks(ui);
        }
    }
    if (!down && ui->mdown[b]) {
        ui->mreleased[b] = true;
        if (b == CUI_MOUSE_LEFT) cui__release_left(ui);
    }
    if (!down && ui->mdown[b] && ui->mpressed[b]) {
        /* a tap on a trackpad is over before a frame: what follows the held button must see it held once */
        ui->mreleased[b] = false;
        ui->mrelease_next[b] = true;
        return;
    }
    ui->mdown[b] = down;
}

/** Keep a press or release for a later frame. Presses and releases take turns, so when the list is full a
 * new one and the last one undo each other. */
static void cui__button_later(cui_ctx *ui, cui_mouse_button b, bool down) {
    int n = ui->mlater_n[b];
    if (n && ui->mlater[b][n - 1].down == down) return;
    if (n == CUI_COUNTOF(ui->mlater[b])) { ui->mlater_n[b]--; return; }
    const bool moved = ui->mouse_next.waits;
    ui->mlater[b][n].x = moved ? ui->mouse_next.x : ui->mx; ui->mlater[b][n].y = moved ? ui->mouse_next.y : ui->my;
    ui->mlater[b][n].inside = moved ? ui->mouse_next.inside : ui->mouse_inside;
    ui->mlater[b][n].down = down;
    ui->mlater_n[b]++;
}

/** Once a frame has seen a release, hand over what waited for it: presses and releases up to the next
 * release, or else where the pointer went. */
static void cui__pointer_due(cui_ctx *ui) {
    bool again = false;   /* the pointer stays where one of them happened until the next frame has seen it */
    for (int b = 0; b < 3; b++) {
        int done = 0;
        while (done < ui->mlater_n[b] && !(ui->mlater[b][done].down && (ui->mreleased[b] || ui->mrelease_next[b]))) {
            ui->mx = ui->mlater[b][done].x; ui->my = ui->mlater[b][done].y; ui->mouse_inside = ui->mlater[b][done].inside;
            cui__mouse_button(ui, (cui_mouse_button)b, ui->mlater[b][done].down);
            done++;
        }
        again |= done > 0 || ui->mreleased[b];
        ui->mlater_n[b] -= done;
        memmove(ui->mlater[b], ui->mlater[b] + done, sizeof ui->mlater[b][0] * (size_t)ui->mlater_n[b]);
    }
    if (again || ui->mouse_next.waits) cui__poke(ui);
    if (!ui->mouse_next.waits) return;
    again &= ui->mouse_next.x != ui->mx || ui->mouse_next.y != ui->my || ui->mouse_next.inside != ui->mouse_inside;
    if (again) return;
    ui->mx = ui->mouse_next.x; ui->my = ui->mouse_next.y; ui->mouse_inside = ui->mouse_next.inside;
    ui->mouse_next.waits = false;
    cui__pointer_away(ui);
}

void cui_input_mouse_button(cui_ctx *ui, cui_mouse_button b, bool down) {
    if ((int)b < 0 || (int)b > 2) return;
    const cui_input_event event = { .kind = CUI_INPUT_MOUSE_BUTTON, .button = b, .down = down };
    if (cui__input_handled(ui, &event)) return;
    cui__poke(ui);
    ui->mods_held = true;
    /* a press before any frame saw the release of the last one waits: what that one held must see it end first */
    if (ui->mlater_n[b] || ui->mouse_next.waits || (down && ui->mreleased[b] && !ui->mpressed[b])) cui__button_later(ui, b, down);
    else cui__mouse_button(ui, b, down);
}

void cui_input_scroll_phase(cui_ctx *ui, cui_scroll_phase phase) {
    const cui_input_event event = { .kind = CUI_INPUT_SCROLL_PHASE, .phase = phase };
    if (cui__input_handled(ui, &event)) return;
    if (phase == ui->trackpad.phase) return;
    if (phase == CUI_SCROLL_CANCELLED) {
        if (ui->trackpad.owner) ui->trackpad.cancelled = ui->trackpad.owner;   /* a second one before a frame has none */
        phase = CUI_SCROLL_MOMENTUM;
    } else if (phase == CUI_SCROLL_MOMENTUM && ui->trackpad.phase == CUI_SCROLL_FINGERS && !ui->trackpad.decided) {
        ui->trackpad.way.x += ui->scroll_dx; ui->trackpad.way.y += ui->scroll_dy;   /* a flick can be over before a frame saw it */
        ui->trackpad.lift = ui->frame + 1;
    }
    if (phase != CUI_SCROLL_MOMENTUM) { ui->trackpad.owner = 0; ui->trackpad.way = (cui_vec2){ 0, 0 }; ui->trackpad.decided = ui->trackpad.passed = false; }
    ui->trackpad.phase = phase;
    cui__poke(ui);
}

void cui_input_scroll(cui_ctx *ui, float dx, float dy) {
    const cui_input_event event = { .kind = CUI_INPUT_SCROLL, .delta = {dx, dy} };
    if (cui__input_handled(ui, &event)) return;
    ui->mods_held = true;
    if (ui->trackpad.owner) {
        if (ui->trackpad.phase == CUI_SCROLL_MOMENTUM) return;   /* the row settles by itself */
        dy = 0;
    }
    ui->scroll_dx += dx;
    ui->scroll_dy += dy;
    cui__poke(ui);
}

void cui_input_pinch(cui_ctx *ui, float scale) {
    if (!(scale > 0) || !isfinite(scale)) return;
    const cui_input_event event = { .kind = CUI_INPUT_PINCH, .scale = scale };
    if (cui__input_handled(ui, &event)) return;
    ui->pinch = cui__clampf(ui->pinch + logf(scale), -7, 7);   /* a thousandfold each way */
    cui__poke(ui);
}

/* ---- multi-touch ---- */

static bool cui__touch_slot(int finger) { return finger >= 0 && finger < CUI_TOUCH_MAX; }

/* the active touch that landed earliest; on the frame the last finger lifts,
 * the lifted touch that landed earliest; otherwise -1 */
static int cui__touch_first(cui_ctx *ui) {
    int best = -1, lifted = -1;
    for (int i = 0; i < CUI_TOUCH_MAX; i++) {
        if (ui->tdown[i] && (best < 0 || ui->tland[i] < ui->tland[best])) best = i;
        if (ui->treleased[i] && (lifted < 0 || ui->tland[i] < ui->tland[lifted])) lifted = i;
    }
    return best >= 0 ? best : lifted;
}

void cui_input_touch(cui_ctx *ui, int finger, bool down, float x, float y) {
    if (!cui__touch_slot(finger)) return;
    const cui_input_event event = { .kind = CUI_INPUT_TOUCH, .finger = finger, .position = {x, y}, .down = down };
    if (cui__input_handled(ui, &event)) return;
    cui__poke(ui);
    if (down && !ui->tdown[finger]) { ui->tpressed[finger] = true; ui->tland[finger] = ui->tland_seq++; }
    if (!down && ui->tdown[finger]) ui->treleased[finger] = true;
    if (down || ui->tdown[finger]) { ui->tx[finger] = x; ui->ty[finger] = y; }   /* where it lifted stays readable this frame */
    ui->tdown[finger] = down;
}

void cui_input_touch_move(cui_ctx *ui, int finger, float x, float y) {
    if (!cui__touch_slot(finger)) return;
    const cui_input_event event = { .kind = CUI_INPUT_TOUCH_MOVE, .finger = finger, .position = {x, y}, .down = true };
    if (cui__input_handled(ui, &event)) return;
    if (!ui->tdown[finger]) return;
    if (x != ui->tx[finger] || y != ui->ty[finger]) cui__poke(ui);
    ui->tx[finger] = x; ui->ty[finger] = y;
}

void cui_input_touch_cancel(cui_ctx *ui, int finger) {
    if (!cui__touch_slot(finger)) return;
    cui_input_touch(ui, finger, false, ui->tx[finger], ui->ty[finger]);
}

int cui_touch_count(cui_ctx *ui) {
    int n = 0;
    for (int i = 0; i < CUI_TOUCH_MAX; i++) n += ui->tdown[i];
    return n;
}

bool cui_touch_down(cui_ctx *ui, int finger) {
    if (finger < 0) finger = cui__touch_first(ui);
    return cui__touch_slot(finger) && ui->tdown[finger];
}
bool cui_touch_pressed(cui_ctx *ui, int finger) {
    if (finger < 0) finger = cui__touch_first(ui);
    return cui__touch_slot(finger) && ui->tpressed[finger];
}
bool cui_touch_released(cui_ctx *ui, int finger) {
    if (finger < 0) finger = cui__touch_first(ui);
    return cui__touch_slot(finger) && ui->treleased[finger];
}

cui_vec2 cui_touch_pos(cui_ctx *ui, int finger) {
    cui_vec2 v = { -1e6f, -1e6f };
    if (finger < 0) finger = cui__touch_first(ui);   /* the touch that landed first */
    if (cui__touch_slot(finger) && (ui->tdown[finger] || ui->treleased[finger])) { v.x = ui->tx[finger]; v.y = ui->ty[finger]; }
    return v;
}

static bool cui__key_state(cui_ctx *ui, const cui_input_event *event) {
    bool valid = event->key > 0 && event->key < CUI_KEY_COUNT;
    bool repeat = valid && event->down && ui->kdown[event->key];
    ui->mods = ui->mods_next = event->mods;
    if (valid) {
        ui->kdown[event->key] = event->down;
        if (!event->down) ui->component_input.blocked_keys[event->key] = false;
    }
    cui__poke(ui);
    return repeat;
}
static void cui__key_action(cui_ctx *ui, const cui_input_event *event) {
    if (event->key > 0 && event->key < CUI_KEY_COUNT && event->down && ui->kpressed[event->key] < 255) {
        ui->kpressed[event->key]++;
        ui->kmods[event->key] = (uint8_t)event->mods;
    }
}
void cui_input_key(cui_ctx *ui, cui_key key, bool down, int mods) {
    const cui_input_event event = { .kind = CUI_INPUT_KEY, .key = key, .down = down, .mods = mods };
    if (cui__input_handled(ui, &event)) return;
    /* Outside opt-in dispatch a release does not sample the modifiers, and a press keeps those it came
     * with until a frame has seen it, or a quick Ctrl+C whose Ctrl is up by then reads as a C. */
    const int previous_mods = ui->mods, next_mods = ui->mods_next;
    cui__key_state(ui, &event);
    if (key == CUI_KEY_NONE) { if (ui->mods_held) ui->mods = previous_mods; }
    else if (down) ui->mods_held = true;
    else { ui->mods = previous_mods; ui->mods_next = next_mods; }
    cui__key_action(ui, &event);
}

void cui_input_file_hover(cui_ctx *ui, bool hovering, float x, float y) {
    x /= ui->zoom; y /= ui->zoom;
    ui->drag_hover = hovering;
    ui->drag_x = x; ui->drag_y = y;
    if (hovering) { ui->mx = x; ui->my = y; ui->mouse_inside = true; ui->mouse_next.waits = false; }
    cui__poke(ui);
}

void cui_input_file_drop(cui_ctx *ui, const char *const *paths, int count, float x, float y) {
    x /= ui->zoom; y /= ui->zoom;
    ui->drag_hover = false;
    for (int i = 0; i < count && ui->drop_count < 64; i++) {
        if (!paths[i]) continue;
        size_t n = strlen(paths[i]) + 1;
        if (ui->drop_used + n > ui->drop_cap) {
            size_t cap = ui->drop_cap ? ui->drop_cap * 2 : 1024;
            while (cap < ui->drop_used + n) cap *= 2;
            ui->drop_buf = cui__realloc(ui, ui->drop_buf, cap);
            ui->drop_cap = cap;
        }
        memcpy(ui->drop_buf + ui->drop_used, paths[i], n);
        ui->drop_off[ui->drop_count++] = (int)ui->drop_used;
        ui->drop_used += n;
    }
    ui->drop_x = x; ui->drop_y = y;
    ui->mx = x; ui->my = y; ui->mouse_next.waits = false;
    ui->drop_claimed = false;
    cui__poke(ui);
}

int cui_dropped_file_count(cui_ctx *ui) { return ui->drop_claimed ? 0 : ui->drop_count; }
const char *cui_dropped_file(cui_ctx *ui, int index) {
    if (index < 0 || index >= ui->drop_count) return NULL;
    return ui->drop_buf + ui->drop_off[index];
}
bool cui_file_drag_active(cui_ctx *ui) { return ui->drag_hover; }
cui_vec2 cui_file_drag_pos(cui_ctx *ui) {
    return ui->drop_count ? (cui_vec2){ ui->drop_x, ui->drop_y } : (cui_vec2){ ui->drag_x, ui->drag_y };
}
void cui_claim_dropped_files(cui_ctx *ui) { ui->drop_claimed = true; }

void cui_input_preedit(cui_ctx *ui, const char *utf8, int caret) {
    int n = utf8 ? (int)strlen(utf8) : 0;
    if (n >= (int)sizeof(ui->preedit.text)) n = (int)sizeof(ui->preedit.text) - 1;
    while (n > 0 && ((unsigned char)utf8[n] & 0xC0) == 0x80) n--;   /* whole code points only */
    if (n) memcpy(ui->preedit.text, utf8, (size_t)n);
    ui->preedit.text[n] = 0;
    ui->preedit.len = n;
    ui->preedit.caret = caret < 0 || caret > n ? n : caret;
    cui__poke(ui);
}

const char *cui_preedit_text(cui_ctx *ui, int *caret) {
    if (caret) *caret = ui->preedit.caret;
    return ui->preedit.text;
}

void cui_set_text_input_rect(cui_ctx *ui, cui_rect caret) {
    float z = ui->zoom;   /* the platform's points, without the zoom */
    caret.x *= z; caret.y *= z; caret.w *= z; caret.h *= z;
    if (ui->platform.set_text_input_rect) ui->platform.set_text_input_rect(ui->platform.user, caret);
}

/* Whether a byte belongs in typed text: anything but an ASCII control character, so all of UTF-8. */
static bool cui__typed_byte(char c) { return (unsigned char)c >= 32 && c != 127; }

void cui_input_text(cui_ctx *ui, const char *utf8) {
    if (!utf8) return;
    /* X11 and Wayland send "\r", "\t", "\b", "\x1b" and "\x7f" as text after the key event
     * of Enter, Tab, Backspace, Escape and Delete. Keys handle those, so neither the input
     * hook nor text_in sees them. */
    size_t len = 0, kept = 0;
    for (; utf8[len]; len++) kept += cui__typed_byte(utf8[len]);
    if (!kept) return;
    if (kept < len) {
        char *typed = cui__frame_alloc(ui, kept + 1);   /* zeroed, so it ends with a NUL */
        if (!typed) return;
        for (size_t i = 0, n = 0; i < len; i++) if (cui__typed_byte(utf8[i])) typed[n++] = utf8[i];
        utf8 = typed;
    }
    const cui_input_event event = { .kind = CUI_INPUT_TEXT, .text = utf8 };
    ui->preedit.len = 0;   /* committed: the composition is over */
    ui->preedit.text[0] = 0;
    if (cui__input_handled(ui, &event)) return;
    if ((size_t)ui->text_in_len + kept >= sizeof ui->text_in) return;
    memcpy(ui->text_in + ui->text_in_len, utf8, kept + 1);
    ui->text_in_len += (int)kept;
    cui__poke(ui);
}

/* Pending IME edits from the platform layer (queued between frames by the backend and
 * applied to the focused edit inside the frame by cui__edit_logic). Offsets are in code
 * points; the selection may be a caret (start == end). */
void cui_input_selection(cui_ctx *ui, int start_cp, int end_cp) {
    ui->ime.select.start = start_cp;
    ui->ime.select.end = end_cp;
    ui->ime.select.set = true;
    cui__poke(ui);
}

/* Queue one replacement, or reject it whole: a desynced range, an overflowing
 * start + del, or an insert longer than the buffer the core applies it through
 * never changes a pending replacement. The caller keeps the full deletion
 * request and sends the insert in chunks instead of losing it to a truncation. */
static bool cui__ime_replace(cui_ctx *ui, int start_cp, int del_cp, const char *utf8) {
    if (start_cp < 0 || del_cp < 0 || del_cp > INT_MAX - start_cp) return false;
    const char *src = utf8 ? utf8 : "";
    size_t n = strlen(src);
    if (n >= sizeof ui->ime.text) return false;
    ui->ime.replace.start = start_cp;
    ui->ime.replace.del = del_cp;
    ui->ime.replace.end_sel = -1;   /* caret after insert unless overridden below */
    ui->ime.replace.end_sel2 = -1;
    ui->ime.replace.set = true;
    memcpy(ui->ime.text, src, n);
    ui->ime.text[n] = 0;
    return true;
}

void cui_input_replace(cui_ctx *ui, int start_cp, int del_cp, const char *utf8) {
    if (cui__ime_replace(ui, start_cp, del_cp, utf8)) cui__poke(ui);
}

/* one nativeReplaceRange call: replace a code point range and place the resulting caret
 * (base/extent in code points) in the same frame, Flutter setEditingState shape; the
 * IME's tag no longer needs a separate stale \x07 selection report after every key */
void cui_input_replace_sel(cui_ctx *ui, int start_cp, int del_cp,
                           const char *utf8, int base_cp, int extent_cp) {
    /* a rejected replacement leaves the pending delta and its selection
     * endpoints untouched (a queued selection report survives to be applied) */
    if (!cui__ime_replace(ui, start_cp, del_cp, utf8)) return;
    ui->ime.replace.end_sel = base_cp;
    ui->ime.replace.end_sel2 = extent_cp;
    cui__poke(ui);
}

void cui_input_visible(cui_ctx *ui, bool visible) {
    if (visible == ui->window_visible) return;
    ui->window_visible = visible;
    cui__poke(ui);
}

void cui_input_focus(cui_ctx *ui, bool focused) {
    const cui_input_event event = { .kind = CUI_INPUT_FOCUS, .focused = focused };
    if (cui__input_handled(ui, &event)) return;
    bool was = ui->window_focused;
    ui->window_focused = focused;
    if (focused) ui->window_visible = true;   /* (a platform that reports only the hiding) */
    if (focused && !was) ui->caret_time = ui->time;   /* it blinks again from here */
    if (!focused && was) cui__close_popups_on_blur(ui);   /* another window or app took the keyboard: menus and popovers go */
    if (!focused) {
        memset(ui->kdown, 0, sizeof ui->kdown);
        memset(ui->component_input.blocked_keys, 0, sizeof ui->component_input.blocked_keys);
        /* a held left button counts as released where the pointer was last seen */
        if (ui->mdown[CUI_MOUSE_LEFT]) cui__release_left(ui);
        for (int i = 0; i < 3; i++) { if (ui->mdown[i]) ui->mreleased[i] = true; ui->mdown[i] = false; }
        ui->mods_held = false;
        ui->mods = ui->mods_next = 0;
        memset(ui->mlater_n, 0, sizeof ui->mlater_n);
    }
    cui__poke(ui);
}

bool cui_key_pressed(cui_ctx *ui, cui_key k) { return k > 0 && k < CUI_KEY_COUNT && ui->kpressed[k] > 0; }
bool cui_key_take(cui_ctx *ui, cui_key k) {
    if (!cui_key_pressed(ui, k)) return false;
    ui->kpressed[k] = 0;
    return true;
}
bool cui_key_down(cui_ctx *ui, cui_key k) { return k > 0 && k < CUI_KEY_COUNT && ui->kdown[k]; }
int cui_key_mods(cui_ctx *ui) { return ui->mods; }
bool cui_shortcut(cui_ctx *ui, int mods, cui_key key) {
    int relevant = CUI_MOD_SHIFT | CUI_MOD_CTRL | CUI_MOD_ALT | CUI_MOD_SUPER;
    return cui_key_pressed(ui, key) && (ui->kmods[key] & relevant) == mods;
}
cui_vec2 cui_mouse_pos(cui_ctx *ui) {
    if (!ui->in_frame && ui->mouse_next.waits) return ui->mouse_next.inside ? (cui_vec2){ ui->mouse_next.x, ui->mouse_next.y } : (cui_vec2){ -1e6f, -1e6f };
    return (cui_vec2){ ui->mx, ui->my };
}
bool cui_mouse_down(cui_ctx *ui, cui_mouse_button b) {
    if ((int)b < 0 || (int)b > 2) return false;
    if (ui->in_frame) return ui->mdown[b];
    /* between frames: as it is now, also when the next frame still has to see a tap */
    const int n = ui->mlater_n[b];
    return n ? ui->mlater[b][n - 1].down : ui->mdown[b] && !ui->mrelease_next[b];
}
bool cui_mouse_clicked(cui_ctx *ui, cui_mouse_button b) { return (int)b >= 0 && (int)b < 3 && ui->mpressed[b]; }

bool cui_wheel_take(cui_ctx *ui, cui_id id, cui_vec2 *delta) {
    /* a disabled canvas takes nothing, also on the frame it turns disabled, when the wheel was
     * aimed by the previous frame's region */
    if (!id || cui_is_disabled(ui) || ui->scroll_target != id || (ui->scroll_dx == 0 && ui->scroll_dy == 0)) return false;
    if (delta) { delta->x = ui->scroll_dx; delta->y = ui->scroll_dy; }
    ui->scroll_dx = ui->scroll_dy = 0;   /* consumed */
    return true;
}
float cui__take_pinch(cui_ctx *ui, cui_id id) {
    if (!id || ui->pinch == 0 || ui->pinch_target != id || cui_is_disabled(ui)) return 1;
    float scale = expf(ui->pinch);
    ui->pinch = 0;   /* consumed */
    return scale;
}
bool cui_pinch_take(cui_ctx *ui, cui_id id, float *scale) {
    float s = cui__take_pinch(ui, id);
    if (s == 1) return false;
    if (scale) *scale = s;
    return true;
}
bool cui_wants_keyboard(cui_ctx *ui) { return ui->edit != NULL || (ui->in_frame && ui->edit_prev); }
bool cui_wants_mouse(cui_ctx *ui) { return ui->hot != 0 || ui->active != 0; }

/* In the core, not in a component file: the Win32 backend calls it from WM_NCHITTEST in every
 * app, also in one that never draws cui_title_bar. */
cui_title_bar_hit cui_title_bar_hit_test(cui_ctx *ui, float x, float y) {
    x /= ui->zoom; y /= ui->zoom;
    /* between frames the lists hold the last frame; during one (a blocking file dialog keeps
     * the window's messages coming) they hold the frame before */
    const cui_hit *hits = ui->in_frame ? ui->prev_hits : ui->hits;
    int count = ui->in_frame ? ui->prev_hit_count : ui->hit_count;
    uint64_t last = ui->in_frame ? ui->frame - 1 : ui->frame;
    const cui__title_bar_list *bar = ui->title_bar.now.frame == last ? &ui->title_bar.now
                                   : ui->title_bar.before.frame == last ? &ui->title_bar.before : NULL;
    if (!bar || ui->active) return CUI_TITLE_BAR_NONE;
    bool on_bar = false;
    for (int i = 0; i < bar->count && !on_bar; i++)
        on_bar = cui__rect_contains(cui__prev_rect(ui, bar->bars[i]), x, y);
    if (!on_bar) return CUI_TITLE_BAR_NONE;
    for (int i = count - 1; i >= 0; i--) {
        const cui_hit *h = &hits[i];
        if (!(h->flags & (CUI_NF_INTERACTIVE | CUI_NF_BLOCKER | CUI_NF_HIT_OPAQUE)) || !cui__rect_contains(h->rect, x, y)) continue;
        return h->id && h->id == bar->maximize ? CUI_TITLE_BAR_MAXIMIZE : CUI_TITLE_BAR_NONE;
    }
    return CUI_TITLE_BAR_CAPTION;
}

void cui__set_cursor(cui_ctx *ui, cui_cursor c) { ui->cursor = c; }
void cui_set_cursor(cui_ctx *ui, cui_cursor c) {
    if ((int)c >= 0 && c < CUI_CURSOR_COUNT) cui__set_cursor(ui, c);
}

bool cui__scroll_reaches(cui_ctx *ui, cui_id id) {
    if (ui->scroll.count > CUI_COUNTOF(ui->scroll.areas)) return true;
    for (int i = 0; i < ui->scroll.count; i++) if (ui->scroll.areas[i] == id) return true;
    return false;
}

/** Tell the events of one scroll from those of the next, and note what is under the pointer when one begins. */
static void cui__scroll_track(cui_ctx *ui) {
    /* a click may open a list or focus a dial under the pointer: the wheel is for that now */
    for (int i = 0; i < 3; i++) if (ui->mpressed[i] || ui->mreleased[i]) ui->scroll.last = -1;
    if (ui->scroll_dx == 0 && ui->scroll_dy == 0) return;
    const float dx = ui->mx - ui->scroll.x, dy = ui->my - ui->scroll.y;
    bool begins = ui->trackpad.phase != CUI_SCROLL_WHEEL && !ui->trackpad.decided;   /* the fingers have just come down */
    /* momentum stays with what the fingers scrolled, wherever the pointer goes */
    if (ui->trackpad.phase != CUI_SCROLL_MOMENTUM) begins |= ui->mods != ui->scroll.mods;
    if (ui->trackpad.phase == CUI_SCROLL_WHEEL) begins |= ui->time - ui->scroll.last > CUI__SCROLL_REST || dx * dx + dy * dy > 64;
    bool left = false;   /* one of them is still there */
    cui_id under[CUI_COUNTOF(ui->scroll.areas)];
    int count = 0;
    for (int i = ui->prev_hit_count - 1; i >= 0; i--) {
        const cui_hit *h = &ui->prev_hits[i];
        if (!cui__rect_contains(h->rect, ui->mx, ui->my)) continue;
        if (h->flags & CUI__SCROLL_AREAS) {
            left |= cui__scroll_reaches(ui, h->id);
            if (count < CUI_COUNTOF(under)) under[count] = h->id;
            count++;
        }
        if (h->flags & CUI_NF_BLOCKER) break;
    }
    if (begins || (!left && ui->trackpad.phase != CUI_SCROLL_MOMENTUM)) {
        memcpy(ui->scroll.areas, under, sizeof under);
        ui->scroll.count = count;
    }
    ui->scroll.last = ui->time;
    ui->scroll.x = ui->mx; ui->scroll.y = ui->my; ui->scroll.mods = ui->mods;
}

/* ------------------------------------------------------------------------ */
/* Interaction                                                              */
/* ------------------------------------------------------------------------ */

/** Consume the vertical input routed to a control independently of the horizontal axis. */
float cui__take_vertical_wheel(cui_ctx *ui, cui_id id) {
    if (ui->scroll_target == id) {
        float delta = ui->scroll_dy;
        ui->scroll_dy = 0;
        return delta;
    }
    cui__vertical_wheel *vertical = cui__state_lazy(ui, id ^ CUI__VERTICAL_WHEEL_STATE, sizeof *vertical, false);
    if (!vertical || vertical->frame != ui->frame) return 0;
    float delta = vertical->delta;
    vertical->delta = 0;
    return delta;
}

/** Whether this scroll goes sideways, so a row or a carousel may take it. A wheel tells with each event. Fingers
 * tell once, by the first few points together: they often come down with a point the other way. */
static bool cui__scroll_swipes(cui_ctx *ui) {
    cui_vec2 *way = &ui->trackpad.way;
    if (ui->trackpad.phase == CUI_SCROLL_WHEEL) *way = (cui_vec2){ ui->scroll_dx, ui->scroll_dy };
    else {
        bool lifted = ui->trackpad.phase == CUI_SCROLL_MOMENTUM;
        if (ui->trackpad.decided || (lifted && ui->trackpad.lift != ui->frame)) return false;
        if (!lifted) { way->x += ui->scroll_dx; way->y += ui->scroll_dy; }
        ui->trackpad.decided = fabsf(way->x) + fabsf(way->y) > 0.1f;
        if (!ui->trackpad.decided) return false;
    }
    return fabsf(way->x) > fabsf(way->y);
}

/** Resolve pointer hits against the previous layout, and choose the deepest compatible wheel target
 * before any widget is built. */
static void cui__compute_hot(cui_ctx *ui) {
    ui->hot = 0; ui->hot_layer = 0; ui->scroll_target = 0; ui->pinch_target = 0;
    if (!ui->mouse_inside) return;
    cui__scroll_track(ui);
    bool found_hot = false, fits = false;
    if (ui->trackpad.owner && ui->scroll_dx != 0) { ui->scroll_target = ui->trackpad.owner; fits = true; }   /* also when the row slid from under the pointer */
    ui->trackpad.claimed = false;
    /* the wheel goes to the innermost scroll area that can move that way, so a
     * sideways strip (tabs, a board) inside a page does not swallow the page scroll */
    bool shift = (ui->mods & CUI_MOD_SHIFT) != 0;
    bool swipes = cui__scroll_swipes(ui);
    /* until the direction is known a row under the pointer holds the scroll back, and nothing behind it moves */
    bool waits = ui->trackpad.phase == CUI_SCROLL_FINGERS && !ui->trackpad.decided;
    const bool passed = ui->trackpad.passed;
    ui->trackpad.passed |= waits && (ui->trackpad.way.x != 0 || ui->trackpad.way.y != 0);   /* unless a row or a carousel holds them back */
    ui->scroll_dx += ui->trackpad.held.x; ui->scroll_dy += ui->trackpad.held.y;
    ui->trackpad.held = (cui_vec2){ 0, 0 };
    /* by the larger axis: a trackpad's vertical swipe drifts a little sideways, and that drift
     * must not hand the swipe to a code block or other sideways strip under the pointer */
    bool want_x = swipes || (ui->scroll_dx != 0 && fabsf(ui->scroll_dx) >= fabsf(ui->scroll_dy)) || (shift && ui->scroll_dy != 0);
    bool want_y = ui->scroll_dy != 0 && !want_x;
    uint32_t wheel = !shift && ui->scroll_dy != 0
        ? (ui->scroll_dy > 0 ? CUI_HIT_WHEEL_UP : CUI_HIT_WHEEL_DOWN) : 0;
    for (int i = ui->prev_hit_count - 1; i >= 0; i--) {
        const cui_hit *h = &ui->prev_hits[i];
        if (!cui__rect_contains(h->rect, ui->mx, ui->my)) continue;
        cui_hit late = *h;   /* the page brought it here while it scrolls: it does not take the scroll */
        late.flags &= ~(uint32_t)CUI__SCROLL_AREAS;
        if ((want_x || want_y) && !cui__scroll_reaches(ui, h->id)) h = &late;
        if (!fits && (h->flags & wheel)) {
            if (want_x) {
                /* The enclosing scroll view builds first and must see only X. */
                cui__vertical_wheel *vertical = cui_state(ui, h->id ^ CUI__VERTICAL_WHEEL_STATE, sizeof *vertical);
                *vertical = (cui__vertical_wheel){ ui->frame, ui->scroll_dy };
                ui->scroll_dy = 0;
                wheel = 0;
            } else {
                ui->scroll_target = h->id;
                fits = true;
            }
        }
        if ((h->flags & (CUI_NF_SCROLL_X | CUI_NF_SCROLL_Y)) && !fits) {
            cui_scroll_state *ss = cui_state(ui, h->id, sizeof *ss);
            bool can = (want_x && (h->flags & CUI_NF_SCROLL_X) && ss->content_w > ss->view_w + 0.5f) ||
                       (want_y && (h->flags & CUI_NF_SCROLL_Y) && ss->content_h > ss->view_h + 0.5f) ||
                       (want_y && ss->strip && ss->content_w > ss->view_w + 0.5f);   /* a strip takes the up and down wheel sideways */
            /* no wheel yet (input the app gives in the middle of a frame): the innermost area that can move at all, not one
             * that fits its content (a short code block in a conversation) */
            if (!want_x && !want_y)
                can = ((h->flags & CUI_NF_SCROLL_X) && ss->content_w > ss->view_w + 0.5f) || ((h->flags & CUI_NF_SCROLL_Y) && ss->content_h > ss->view_h + 0.5f);
            if (!ui->scroll_target || can) ui->scroll_target = h->id;
            fits = can;
        }
        if (!found_hot && (h->flags & (CUI_NF_INTERACTIVE | CUI_NF_BLOCKER | CUI_NF_HIT_OPAQUE))) {
            if (h->flags & CUI_NF_INTERACTIVE) ui->hot = h->id;
            ui->hot_layer = h->layer;
            found_hot = true;
        }
        if (h->flags & CUI_HIT_WHEEL_X) swipes = waits = false;
        /* the row under the pointer, not one below a popover */
        if (!fits && (swipes || waits) && !passed && (h->flags & CUI_HIT_SWIPE) && found_hot && h->layer == ui->hot_layer) {
            ui->scroll_target = h->id; fits = true;
            if (waits) { ui->trackpad.passed = false; ui->trackpad.held = (cui_vec2){ ui->scroll_dx, ui->scroll_dy }; ui->scroll_dx = ui->scroll_dy = 0; }
            else if (ui->trackpad.phase != CUI_SCROLL_WHEEL) { ui->trackpad.owner = h->id; ui->trackpad.claimed = true; ui->scroll_dx = ui->trackpad.way.x; }
        }
        if (h->flags & CUI_NF_BLOCKER) break;
        if (found_hot && fits) break;
    }
    if (ui->pinch == 0) return;
    /* a pinch only zooms: it passes the scroll areas on the way, but not a popup over the canvas */
    for (int i = ui->prev_hit_count - 1; i >= 0 && !ui->pinch_target; i--) {
        const cui_hit *h = &ui->prev_hits[i];
        if (!cui__rect_contains(h->rect, ui->mx, ui->my)) continue;
        if ((h->flags & CUI_HIT_PINCH) && h->layer == ui->hot_layer) ui->pinch_target = h->id;
        if (h->flags & CUI_NF_BLOCKER) break;
    }
}

/* A popup has its own layer but stays in the Tab scope of its modal. A closed popup leaves
 * that scope; with closed_popups it still counts, for as long as its record keeps its parent
 * (a few frames after it closes). */
bool cui__layer_in_modal(cui_ctx *ui, cui_id layer, cui_id modal, bool closed_popups) {
    for (int depth = 0; depth <= ui->popup_count; depth++) {
        if (layer == modal) return true;
        cui_popup *popup = cui__popup_get(ui, layer, false);
        if (!popup || (!popup->open && !closed_popups)) return false;
        layer = popup->parent_layer;
    }
    return false;
}

static void cui__keyboard_tab(cui_ctx *ui, cui_id tab_owner) {
    bool tab_kept = tab_owner && tab_owner == ui->focus;   /* a code editor types the Tab */
    if (cui_key_pressed(ui, CUI_KEY_TAB) && !(ui->mods & CUI_MOD_CTRL) && ui->prev_focus_count > 0 && !tab_kept) {
        int n = 0, cur = -1;
        int *cand = cui__frame_alloc(ui, sizeof *cand * (size_t)ui->prev_focus_count);
        for (int i = 0; i < ui->prev_focus_count; i++) {
            const cui__focus_entry *entry = &ui->prev_focus_order[i];
            if (ui->prev_modal.id) {
                if (!cui__layer_in_modal(ui, entry->layer, ui->prev_modal.id, false)) continue;
            } else if (entry->scope.inactive || entry->scope.id != ui->prev_active_focus_scope) continue;
            if (entry->id == ui->focus) cur = n;
            cand[n++] = i;
        }
        if (n > 0) {
            int dir = (ui->mods & CUI_MOD_SHIFT) ? -1 : 1;
            int idx = cur < 0 ? (dir > 0 ? 0 : n - 1) : (cur + dir + n) % n;
            const cui__focus_entry *entry = &ui->prev_focus_order[cand[idx]];
            ui->focus = entry->id;
            ui->component_input.focus_owner = entry->component_input ? entry->id : 0;
            ui->focus_visible = true;
        }
        ui->kpressed[CUI_KEY_TAB] = 0;
    }
}

/* Component requests commit against the complete submission. The routing
 * query is used after end_frame or before components in the next frame. */
void cui_request_component_focus(cui_ctx *ui, cui_id id) { ui->component_input.focus_request = id; }
bool cui_component_has_input(cui_ctx *ui, cui_id id) {
    if (!id || !ui->window_focused || ui->focus != id || ui->component_input.focus_owner != id) return false;
    int count = ui->in_frame ? ui->prev_focus_count : ui->focus_count;
    const cui__focus_entry *order = ui->in_frame ? ui->prev_focus_order : ui->focus_order;
    cui_modal_layer modal = ui->in_frame ? ui->prev_modal : ui->modal;
    for (int i = 0; i < count; i++) if (order[i].id == id && order[i].component_input) {
        cui_id layer = order[i].layer;
        if (modal.id && !cui__layer_in_modal(ui, layer, modal.id, false)) return false;
        int z = layer == modal.id ? modal.z : 0;
        for (int p = 0; p < ui->popup_count; p++)
            if (ui->popups[p].id == layer) z = ui->popups[p].z;
        for (int p = 0; p < ui->popup_count; p++)
            if (ui->popups[p].open && ui->popups[p].z > z) return false;
        return true;
    }
    return false;
}

bool cui_input_repeated(cui_ctx *ui) { return ui->component_input.repeated; }
bool cui_window_focused(cui_ctx *ui) { return ui->window_focused; }
bool cui_window_visible(cui_ctx *ui) { return ui->window_visible; }
bool cui_key_action_down(cui_ctx *ui, cui_key key) {
    return cui_key_down(ui, key) && !ui->component_input.blocked_keys[key];
}
cui_id cui_focused_id(cui_ctx *ui) { return ui->focus; }
cui_id cui_hovered_id(cui_ctx *ui) { return ui->active == 0 || ui->active == ui->hot ? ui->hot : 0; }
void cui_focus_id(cui_ctx *ui, cui_id id) {
    if (!ui) return;
    if (!id) {
        if (ui->focus) cui_request_redraw(ui);
        ui->focus = 0;
        ui->focus_next_request = 0;
        ui->component_input.focus_request = 0;
        ui->component_input.focus_owner = 0;
        return;
    }
    if (ui->focus != id) cui_request_redraw(ui);
    ui->focus_next_request = id;
    ui->component_input.focus_request = 0;
}
void cui_dispatch_input(cui_ctx *ui, const cui_input_event *event, cui_input_route_fn route, void *user) {
    ui->component_input.repeated = false;
    if (event->kind == CUI_INPUT_FOCUS) {
        cui_input_focus(ui, event->focused);
        if (route) route(ui, user, event); /* lifecycle only */
        return;
    }
    if (event->kind == CUI_INPUT_KEY) ui->component_input.repeated = cui__key_state(ui, event);
    if (!ui->window_focused) {
        if (event->kind == CUI_INPUT_KEY && event->key > 0 && event->key < CUI_KEY_COUNT && event->down)
            ui->component_input.blocked_keys[event->key] = true;
        return;
    }
    bool handled = route && route(ui, user, event);
    if (event->kind == CUI_INPUT_KEY) {
        bool valid = event->key > 0 && event->key < CUI_KEY_COUNT;
        if (handled && valid && event->down) ui->component_input.blocked_keys[event->key] = true;
        if (!handled && (!valid || !ui->component_input.blocked_keys[event->key])) {
            cui__key_action(ui, event);
            /* A later modifier change must not turn an earlier Ctrl+Tab into Tab. */
            if (event->key == CUI_KEY_TAB && event->down)
                cui__keyboard_tab(ui, ui->component_input.previous_tab_owner);
        }
    } else if (!handled && event->kind == CUI_INPUT_TEXT) cui_input_text(ui, event->text);
}

/** Track focus independently from whether a popup covers keyboard input. */
cui_interact cui__interact(cui_ctx *ui, cui_id id, int flags) {
    cui_interact r;
    memset(&r, 0, sizeof r);
    if (cui_is_disabled(ui)) {
        if (ui->focus == id) ui->focus = 0;
        if (ui->active == id) { ui->active = 0; ui->active_clicked = false; }
        return r;
    }
    if (flags & CUI_IF_FOCUSABLE) {
        CUI__GROW(ui, ui->focus_order, ui->focus_count, ui->focus_cap, 1);
        cui__focus_scope scope = { 0 };
        if (ui->focus_scope_depth) scope = ui->focus_scope_stack[ui->focus_scope_depth - 1];
        ui->focus_order[ui->focus_count++] = (cui__focus_entry){
            .id = id, .layer = ui->current_layer, .scope = scope, .component_input = (flags & CUI_IF_COMPONENT_INPUT) != 0
        };
        if (ui->focus_next_request == id) { ui->focus = id; ui->focus_next_request = 0; }
    }
    bool hovered = ui->hot == id && (ui->active == 0 || ui->active == id);
    bool click_on_press = cui_is_click_on_press(ui) && !(flags & CUI_IF_DRAG);
    r.hovered = hovered;
    if (hovered && ui->mpressed[CUI_MOUSE_LEFT]) {
        ui->active = id;
        ui->active_clicked = false;
        if (flags & CUI_IF_FOCUSABLE) { ui->focus = id; ui->focus_visible = false; }
        else if (!(flags & CUI_IF_KEEP_FOCUS)) { ui->focus = 0; }
        if (ui->click_count >= 2) r.double_clicked = true;
        if (click_on_press || ui->mrelease_next[CUI_MOUSE_LEFT]) {   /* a tap is a click in the frame that sees it */
            r.clicked = true;
            ui->active_clicked = true;
        }
    }
    if (hovered && ui->mpressed[CUI_MOUSE_RIGHT]) r.right_clicked = true;
    r.active = ui->active == id;
    r.pressed = r.active && (ui->mdown[CUI_MOUSE_LEFT] || ui->mpressed[CUI_MOUSE_LEFT]) && (hovered || (flags & CUI_IF_DRAG));
    if (ui->active == id && ui->mreleased[CUI_MOUSE_LEFT]) {
        r.released = true;
        if (hovered && !ui->active_clicked) r.clicked = true;
    }
    r.focused = ui->focus == id;
    if (r.focused && (flags & CUI_IF_COMPONENT_INPUT)) ui->component_input.focus_owner = id;
    /* a click gives focus without a ring; using the keyboard next shows the
     * ring and the keys act on that control, as in a browser. A trigger whose
     * popup is open leaves the keys to the popup. */
    int my_z = 0;
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].id == ui->current_layer) my_z = ui->popups[i].z;
    bool covered = false;   /* an open popup above this control owns the keyboard */
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].open && ui->popups[i].z > my_z) { covered = true; break; }
    r.keyboard_focused = r.focused && !covered;
    if (r.keyboard_focused && !ui->focus_visible && !(flags & CUI_IF_TEXT) &&
        (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE) || cui_key_pressed(ui, CUI_KEY_LEFT) ||
         cui_key_pressed(ui, CUI_KEY_RIGHT) || cui_key_pressed(ui, CUI_KEY_UP) || cui_key_pressed(ui, CUI_KEY_DOWN) ||
         cui_key_pressed(ui, CUI_KEY_HOME) || cui_key_pressed(ui, CUI_KEY_END)))
        ui->focus_visible = true;
    r.focus_visible = r.focused && ui->focus_visible;
    if (r.focused && ui->focus_visible && !(flags & CUI_IF_TEXT)) {
        if (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE)) {
            r.clicked = true;
            r.keyboard_activate = true;
        }
    }
    if (hovered && ui->active == 0) ui->hover_id_for_tooltip = id;
    return r;
}

void cui__mark_interactive(cui_ctx *ui, int node, int flags) {
    cui_node *n = cui__node(ui, node);
    n->flags |= CUI_NF_INTERACTIVE;
    if (flags & CUI_IF_FOCUSABLE) n->flags |= CUI_NF_FOCUSABLE;
}

/* ------------------------------------------------------------------------ */
/* Animation                                                                */
/* ------------------------------------------------------------------------ */

float cui__spring(cui_ctx *ui, cui_spring *s, float target, float duration, float bounce) {
    float motion = ui->theme.motion;
    if (motion <= 0.0f || ui->frame <= 1) { s->x = target; s->v = 0; return target; }
    duration *= motion;
    float w = 2.0f * CUI_PI / duration;
    float k = w * w;
    float c = 2.0f * (1.0f - bounce) * w;
    float dt = ui->step;
    if (dt > 0.1f) dt = 0.1f;
    int steps = (int)ceilf(dt / (1.0f / 240.0f));
    if (steps < 1) steps = 1;
    float h = dt / (float)steps;
    for (int i = 0; i < steps; i++) {
        float a = -k * (s->x - target) - c * s->v;
        s->v += a * h;
        s->x += s->v * h;
    }
    float eps = 0.002f + 0.0005f * fabsf(target);
    if (fabsf(s->x - target) < eps && fabsf(s->v) < eps * 10.0f) { s->x = target; s->v = 0; }
    else ui->animating = true;
    return s->x;
}

float cui__tween(cui_ctx *ui, float *x, float target, float duration) {
    float motion = ui->theme.motion;
    if (motion <= 0.0f || ui->frame <= 1) { *x = target; return target; }
    duration *= motion;
    float a = 1.0f - expf(-ui->step * 4.6f / duration);
    *x += (target - *x) * a;
    if (fabsf(*x - target) < 0.002f) *x = target;
    else ui->animating = true;
    return *x;
}

typedef struct { cui_spring s; bool init; } cui__anim_state;

float cui_animate(cui_ctx *ui, cui_id id, float target) {
    return cui_animate_spring(ui, id, target, 0.4f, 0.0f);
}

float cui_animate_spring(cui_ctx *ui, cui_id id, float target, float duration, float bounce) {
    cui__anim_state *st = cui_state(ui, id ^ 0xA11A11u, sizeof *st);
    if (!st->init) { st->s.x = target; st->init = true; }
    return cui__spring(ui, &st->s, target, duration, bounce);
}

/* y on cubic-bezier(0.4, 0, 0.2, 1) at x: the curve's t for x by bisection (x grows with t) */
static float cui__ease_standard(float x) {
    if (x <= 0) return 0;
    if (x >= 1) return 1;
    float lo = 0, hi = 1, t = x;
    for (int i = 0; i < 24; i++) {
        t = (lo + hi) * 0.5f;
        float u = 1 - t, bx = 3 * u * u * t * 0.4f + 3 * u * t * t * 0.2f + t * t * t;
        if (bx < x) lo = t; else hi = t;
    }
    float u = 1 - t;
    return 3 * u * t * t + t * t * t;   /* y1 = 0, y2 = 1 */
}

typedef struct { float from, to, t, x; bool init; } cui__ease_state;

float cui_animate_ease(cui_ctx *ui, cui_id id, float target, float duration) {
    cui__ease_state *st = cui_state(ui, id ^ 0xEA5Eu, sizeof *st);
    if (!st->init) { st->from = st->to = st->x = target; st->t = 1; st->init = true; }
    if (target != st->to) { st->from = st->x; st->to = target; st->t = 0; }
    float motion = ui->theme.motion;
    if (motion <= 0.0f || ui->frame <= 1 || duration <= 0) st->t = 1;
    else if (st->t < 1) st->t = CUI_MIN(1.0f, st->t + ui->step / (duration * motion));
    st->x = st->from + (st->to - st->from) * cui__ease_standard(st->t);
    if (st->t < 1) ui->animating = true;
    else st->x = st->to;
    return st->x;
}

/* ------------------------------------------------------------------------ */
/* Frame                                                                    */
/* ------------------------------------------------------------------------ */

/** Advance timers by elapsed time and cap only the animation step after idle. */
void cui_begin_frame(cui_ctx *ui, float dt) {
    if (ui->in_frame) cui_end_frame(ui);
    if (!isfinite(dt) || dt < 0) dt = 0;
    /* at most an hour of clock per frame: a first dt of "seconds since 1970" (a last time of 0)
     * would otherwise put the clock where a float cannot tell frames apart, and the spinner,
     * which draws from (float)ui->time, would stop. An idle hour expires every timer anyway. */
    if (dt > 3600.0f) dt = 3600.0f;
    ui->in_frame = true;
    ui->dt = CUI_MIN(dt, 0.25f);
    /* After a frame that asked for no other the host could sleep until input came, and a dt
     * longer than a frame at 20 Hz is that rest. A transition that starts now (a hover fade, a
     * spring) takes one 60 Hz frame's step instead and runs its course. A host that draws on
     * its own at a lower rate keeps its dt, and dt and the clock keep the real time for timers
     * and cui_delta_time. */
    ui->step = !ui->wanted_frame && ui->dt > 0.05f ? 1.0f / 60.0f : ui->dt;
    ui->time += dt;
    cui__flush_clicks(ui);
    ui->frame++;
    ui->animating = false;
    ui->wakeup = -1;
    ui->cursor = CUI_CURSOR_ARROW;
    if (ui->settle_frames > 0) ui->settle_frames--;

    cui__trim_buffers(ui);   /* before anything of this frame is in them */
    ui->building.screen_pointer = NULL;   /* saved positions belong to the previous frame */
    ui->building.overlays = NULL;         /* in frame memory, reset below */
    ui->building.zoom = 1;
    cui__frame_arena_reset(ui);

    /* swap hit lists and focus order */
    { cui_hit *t = ui->prev_hits; ui->prev_hits = ui->hits; ui->hits = t;
      int c = ui->prev_hit_cap; ui->prev_hit_cap = ui->hit_cap; ui->hit_cap = c;
      ui->prev_hit_count = ui->hit_count; ui->hit_count = 0; }
    { cui__focus_entry *t = ui->prev_focus_order; ui->prev_focus_order = ui->focus_order; ui->focus_order = t;
      int c = ui->prev_focus_cap; ui->prev_focus_cap = ui->focus_cap; ui->focus_cap = c;
      ui->prev_focus_count = ui->focus_count; ui->focus_count = 0; }
    ui->prev_modal = ui->modal;
    ui->modal = (cui_modal_layer){0};
    ui->prev_active_focus_scope = ui->active_focus_scope;
    ui->active_focus_scope = 0;
    ui->focus_scope_depth = 0;

    cui__compute_hot(ui);
    if (ui->active && !ui->mdown[0] && !ui->mreleased[0] && !ui->mpressed[0]) { ui->active = 0; ui->active_clicked = false; }

    /* Tab navigation (uses last frame's focus order; stays inside an open modal).
     * Ctrl+Tab is left to the app: it switches documents, as in a browser. */
    ui->component_input.previous_tab_owner = ui->tab_owner;
    cui__keyboard_tab(ui, ui->tab_owner);
    ui->tab_owner = 0;
    if (ui->mpressed[0] && ui->hot == 0) { ui->focus = 0; }

    cui__theme_update(ui);
    cui__fonts_begin_frame(ui);
    if (ui->emoji_hook) ui->emoji_hook(ui, 0);
    cui__draw_reset(ui);

    ui->node_count = 0;
    ui->float_count = 0;
    ui->parent_depth = 0;
    ui->id_depth = 0;
    ui->id_overflow = 0;
    ui->auto_counter[0] = 0;
    ui->disabled_depth = 0;
    ui->disabled_n = 0;
    ui->disabled_overflow = 0;
    ui->click_on_press_n = 0;
    ui->click_on_press_overflow = 0;
    ui->layer_depth = 0;
    ui->current_layer = 0;
    ui->last_node = -1;
    ui->last_id = 0;
    ui->hover_id_for_tooltip = 0;
    ui->edit = NULL;

    int root = cui__node_new(ui, cui__hash_str("#root", 0));
    cui_node *r = cui__node(ui, root);
    r->w = CUI_PX(ui->vw);
    r->h = CUI_PX(ui->vh);
    r->dir = CUI_COLUMN;
    r->direction = (uint8_t)ui->direction;
    r->flags |= CUI_NF_CLIP;
    cui__open(ui, root);

    cui__widgets_begin_frame(ui);
}

#ifndef NDEBUG
/* Debug builds: two interactive parts with one id in the same frame share hover, press and click,
 * so one click is taken by both (a "hide" and a "show" button built in the same frame, one after
 * the other, at the same place). Reported once per id, with both rectangles. */
static int cui__hit_by_id(const void *a, const void *b) {
    const cui_hit *x = *(const cui_hit *const *)a, *y = *(const cui_hit *const *)b;
    return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}

static void cui__report_shared_ids(cui_ctx *ui) {
    static cui_id told[64];   /* ids already reported; at the limit, no more reports */
    static int ntold;
    if (ntold >= 64 || ui->hit_count < 2) return;
    const cui_hit **v = cui__frame_alloc(ui, sizeof *v * (size_t)ui->hit_count);
    int n = 0;
    for (int i = 0; i < ui->hit_count; i++)
        if (ui->hits[i].id && (ui->hits[i].flags & CUI_NF_INTERACTIVE)) v[n++] = &ui->hits[i];
    qsort(v, (size_t)n, sizeof *v, cui__hit_by_id);
    for (int i = 1; i < n && ntold < 64; i++) {
        if (v[i]->id != v[i - 1]->id || (i >= 2 && v[i - 2]->id == v[i]->id)) continue;
        bool seen = false;
        for (int k = 0; k < ntold; k++) seen |= told[k] == v[i]->id;
        if (seen) continue;
        told[ntold++] = v[i]->id;
        cui_rect a = v[i - 1]->rect, b = v[i]->rect;
        fprintf(stderr, "cui: two interactive parts share id %08x in one frame, at (%.0f,%.0f %.0fx%.0f) and (%.0f,%.0f %.0fx%.0f)\n",
                (unsigned)v[i]->id, a.x, a.y, a.w, a.h, b.x, b.y, b.w, b.h);
    }
}
#endif
/* How much of the left end of a segment at `bar` is under the system's window buttons. */
float cui__title_bar_room(cui_rect bar, cui_rect buttons) {
    float end = buttons.x + buttons.w;
    if (buttons.w <= 0 || bar.x >= end || bar.x + bar.w <= buttons.x || bar.y >= buttons.y + buttons.h || bar.y + bar.h <= buttons.y) return 0;
    return CUI_MIN(end + 6 - bar.x, bar.w);
}

/* Asks for another frame if a segment has moved under the system's window buttons or away from them. */
static void cui__title_bar_settle(cui_ctx *ui) {
    const cui__title_bar_list *now = &ui->title_bar.now;
    if (now->frame != ui->frame) return;
    for (int k = 0; k < now->count; k++)
        if (now->room[k] >= 0 && fabsf(cui__title_bar_room(cui__prev_rect(ui, now->bars[k]), now->system_buttons) - now->room[k]) > 0.01f) cui_request_redraw(ui);
}

void cui_end_frame(cui_ctx *ui) {
    if (!ui->in_frame) return;
    cui__widgets_end_frame(ui);
    while (ui->parent_depth > 0) cui__close(ui);

    cui__layout(ui);
    cui__title_bar_settle(ui);
    if (ui->mods != ui->mods_next) cui__poke(ui);   /* what shows the modifiers has not seen this yet */
    ui->mods = ui->mods_next;
    ui->mods_held = false;
    cui__paint(ui);
#ifndef NDEBUG
    cui__report_shared_ids(ui);
#endif

    ui->edit_prev = ui->edit != NULL;
    /* Deferred component focus (a request made during the frame) is applied HERE, before
     * the IME document is published: the document must go out for the field that is
     * focused when the frame ends, not the one that was focused while it was built. */
    {
        cui_id owner = ui->component_input.focus_owner;
        cui_id request = ui->component_input.focus_request;
        if (owner || request) {
            bool owner_present = false, request_present = false;
            for (int i = 0; i < ui->focus_count; i++) {
                const cui__focus_entry *entry = &ui->focus_order[i];
                if (!entry->component_input) continue;
                if (entry->id == owner) owner_present = true;
                if (entry->id == request) request_present = true;
            }
            if (!owner_present && ui->focus == owner) ui->focus = 0;
            if (request_present) {
                if (ui->focus != request) cui_request_redraw(ui);
                ui->focus = request;
                owner = request;
            }
            ui->component_input.focus_owner = ui->focus == owner ? owner : 0;
            ui->component_input.focus_request = 0;
        }
    }
    /* IME document mirror: a fresh copy of the focused edit's document each frame, handed
     * to the platform over the set_edit_doc hook. Nothing is retained in the struct: the
     * hook's copy is the only thing that escapes the frame. */
    const char *doc = NULL;
    int sel_a = 0, sel_b = 0;
    bool pw = false;
    /* only the field that is STILL focused publishes: a snapshot taken before a
     * focus change (cui_focus_id(ui, 0) or another field taking focus later in
     * the frame) would hand the IME a document no editor owns any more */
    if (ui->platform.set_edit_doc && ui->ime.doc_valid
            && ui->ime.doc_edit == ui->edit && ui->ime.doc_field == ui->focus) {
        doc = ui->ime.doc;
        sel_a = ui->ime.doc_base_cp;
        sel_b = ui->ime.doc_ext_cp;
        pw = ui->ime.doc_password;
    }
    ui->ime.doc_valid = false;
    if (ui->platform.set_edit_doc)
        ui->platform.set_edit_doc(ui->platform.user, doc, sel_a, sel_b, pw, ui->edit);
    /* caret blink, tooltips and toasts ask for wakeups through ui->wakeup */
    if (ui->edit) cui__caret_wake(ui);

    /* clear per frame input */
    if (ui->mreleased[0] && !ui->mdown[0]) { ui->active = 0; ui->active_clicked = false; }   /* free for the press that comes next */
    ui->ime.select.set = false;
    ui->ime.replace.set = false;
    for (int i = 0; i < 3; i++) { ui->mpressed[i] = false; ui->mreleased[i] = false; }
    cui__pointer_away(ui);
    for (int i = 0; i < CUI_TOUCH_MAX; i++) { ui->tpressed[i] = false; ui->treleased[i] = false; }
    ui->scroll_dx = ui->scroll_dy = 0;
    ui->trackpad.cancelled = 0;
    ui->pinch = 0;
    memset(ui->kpressed, 0, sizeof ui->kpressed);
    for (int i = 0; i < 3; i++) {
        const bool late = ui->mrelease_next[i] && ui->mdown[i];   /* not down: the window lost the focus meanwhile */
        ui->mrelease_next[i] = false;
        if (!late) continue;
        ui->mdown[i] = false;
        ui->mreleased[i] = true;
        cui__poke(ui);
    }
    cui__pointer_due(ui);
    ui->wanted_frame = cui_needs_redraw(ui);
    ui->text_in_len = 0;
    ui->text_in[0] = 0;
    ui->input_this_frame = false;
    ui->drop_count = 0;
    ui->drop_used = 0;
    ui->drop_claimed = false;

    if (ui->platform.set_cursor) ui->platform.set_cursor(ui->platform.user, ui->cursor);

    cui__state_gc(ui);
    cui__fonts_upload(ui);

    while (ui->dl.cmd_count > 0 && ui->dl.cmd[ui->dl.cmd_count - 1].index_count == 0)
        ui->dl.cmd_count--;
    cui_draw_data *dd = &ui->draw_data;
    dd->vertices = ui->dl.vtx;
    dd->vertex_count = ui->dl.vtx_count;
    dd->indices = ui->dl.idx;
    dd->index_count = ui->dl.idx_count;
    dd->commands = ui->dl.cmd;
    dd->command_count = ui->dl.cmd_count;
    dd->width_px = (int)(ui->vw * ui->scale + 0.5f);
    dd->height_px = (int)(ui->vh * ui->scale + 0.5f);
    dd->clear_color = ui->theme.colors[CUI_TOKEN_BACKGROUND];
    dd->font_atlas = ui->atlas_tex;
    dd->scroll_blits = ui->dl.scroll_blits;
    dd->scroll_blit_count = ui->dl.scroll_blit_count;
    ui->in_frame = false;
}

const cui_draw_data *cui_get_draw_data(cui_ctx *ui) { return &ui->draw_data; }

/* the caret stands still, shown, while another window has the keyboard: no frames for its blink */
double cui__caret_phase(const cui_ctx *ui) { return ui->window_focused ? ui->time - ui->caret_time : 0; }
void cui__caret_wake(cui_ctx *ui) { if (ui->window_focused) cui__wake_in(ui, 0.53f - (float)fmod(ui->time - ui->caret_time, 0.53)); }
void cui__wakeup_after(cui_ctx *ui, float seconds) { cui__wake_in(ui, seconds); }
void cui_request_wakeup(cui_ctx *ui, float seconds) { if (ui) cui__wake_in(ui, seconds); }

void cui_push_focus_scope(cui_ctx *ui, cui_id id, bool active) {
    if (!ui) return;
    int depth = ui->focus_scope_depth;
    bool inactive = !active || (depth && ui->focus_scope_stack[depth - 1].inactive);
    CUI__GROW(ui, ui->focus_scope_stack, depth, ui->focus_scope_cap, 1);
    ui->focus_scope_stack[ui->focus_scope_depth++] = (cui__focus_scope){ id, inactive };
    if (!inactive && id) ui->active_focus_scope = id;
}

void cui_pop_focus_scope(cui_ctx *ui) {
    if (ui && ui->focus_scope_depth) ui->focus_scope_depth--;
}
