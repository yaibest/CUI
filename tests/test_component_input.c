#include <cui/cui.h>
#include <cui/cui_render.h>
#include <stdio.h>
#include <string.h>

static int checks, failed;
#define CHECK(condition) do { checks++; if (!(condition)) { failed++; \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

typedef struct {
    cui_input_event events[8];
    int count;
    bool consume;
} observer;

static bool observe(cui_ctx *ui, const cui_input_event *event, void *user) {
    (void)ui;
    observer *o = user;
    if (o->count < 8) o->events[o->count++] = *event;
    return o->consume;
}

static void test_pointer_observer(cui_ctx *ui) {
    observer o = {0};
    cui_set_input_hook(ui, observe, &o);
    cui_input_mouse_move(ui, 30, 40);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    cui_input_mouse_move(ui, 55, 65);
    cui_input_scroll(ui, -1, 2);
    CHECK(cui_mouse_down(ui, CUI_MOUSE_LEFT));
    CHECK(cui_mouse_pos(ui).x == 55 && cui_mouse_pos(ui).y == 65);
    cui_input_focus(ui, false);
    CHECK(!cui_window_focused(ui) && !cui_mouse_down(ui, CUI_MOUSE_LEFT));
    cui_input_mouse_leave(ui);
    CHECK(o.count == 6);
    CHECK(o.events[0].kind == CUI_INPUT_MOUSE_MOVE && o.events[0].position.x == 30);
    CHECK(o.events[1].kind == CUI_INPUT_MOUSE_BUTTON &&
          o.events[1].down && o.events[1].button == CUI_MOUSE_LEFT);
    CHECK(o.events[2].kind == CUI_INPUT_MOUSE_MOVE && o.events[2].position.y == 65);
    CHECK(o.events[3].kind == CUI_INPUT_SCROLL &&
          o.events[3].delta.x == -1 && o.events[3].delta.y == 2);
    CHECK(o.events[4].kind == CUI_INPUT_FOCUS && !o.events[4].focused);
    CHECK(o.events[5].kind == CUI_INPUT_MOUSE_LEAVE);
    o.consume = true;
    cui_input_focus(ui, true);
    CHECK(o.count == 7 && !cui_window_focused(ui));
    cui_set_input_hook(ui, NULL, NULL);
    cui_input_focus(ui, true);
    CHECK(o.count == 7 && cui_window_focused(ui));
}

static bool take_key(cui_ctx *ui, void *user, const cui_input_event *event) {
    int *calls = user;
    CHECK(event->kind == CUI_INPUT_KEY && event->key == CUI_KEY_TAB);
    CHECK(cui_key_down(ui, CUI_KEY_TAB) == event->down);
    CHECK(cui_input_repeated(ui) == (*calls == 1));
    (*calls)++;
    return true;
}

static void test_canvas_dispatch(cui_ctx *ui) {
    cui_begin_frame(ui, 0);
    const cui_canvas_opts opts = { .focusable = true, .component_input = true };
    cui_canvas_ex(ui, "canvas", CUI_PX(100), CUI_PX(80), NULL, NULL, 0, &opts);
    cui_id canvas = cui_last_id(ui);
    cui_request_component_focus(ui, canvas);
    cui_end_frame(ui);
    CHECK(cui_component_has_input(ui, canvas));

    cui_begin_frame(ui, 0);
    int calls = 0;
    cui_input_event tab = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_TAB, .down = true };
    cui_dispatch_input(ui, &tab, take_key, &calls);
    cui_dispatch_input(ui, &tab, take_key, &calls);
    CHECK(cui_focused_id(ui) == canvas && cui_key_down(ui, CUI_KEY_TAB));
    CHECK(!cui_key_pressed(ui, CUI_KEY_TAB) && !cui_key_action_down(ui, CUI_KEY_TAB));
    tab.down = false;
    cui_dispatch_input(ui, &tab, take_key, &calls);
    CHECK(calls == 3 && !cui_key_down(ui, CUI_KEY_TAB));
    cui_end_frame(ui);
    CHECK(!cui_component_has_input(ui, canvas));
}

typedef struct {
    cui_id canvas;
    int key_calls, text_calls;
} canvas_route;

static bool route_canvas(cui_ctx *ui, void *user, const cui_input_event *event) {
    canvas_route *route = user;
    if (!cui_component_has_input(ui, route->canvas)) return false;
    if (event->kind == CUI_INPUT_KEY && event->key == CUI_KEY_ENTER) {
        CHECK(!cui_input_repeated(ui));
        route->key_calls++;
        return true;
    }
    if (event->kind == CUI_INPUT_TEXT) {
        CHECK(event->text[0] == 'a' && event->text[1] == 0);
        route->text_calls++;
        return true;
    }
    return false;
}

static void test_tab_then_input(cui_ctx *ui) {
    const cui_canvas_opts opts = { .focusable = true, .component_input = true };
    canvas_route route = {0};
    cui_begin_frame(ui, 0);
    cui_button(ui, "Before canvas");
    cui_id first = cui_last_id(ui);
    cui_canvas_ex(ui, "canvas", CUI_PX(100), CUI_PX(80), NULL, NULL, 0, &opts);
    route.canvas = cui_last_id(ui);
    cui_end_frame(ui);

    cui_begin_frame(ui, 0);
    cui_input_event tab = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_TAB, .down = true };
    cui_dispatch_input(ui, &tab, route_canvas, &route);
    CHECK(cui_focused_id(ui) == first && !cui_component_has_input(ui, route.canvas));
    tab.down = false;
    cui_dispatch_input(ui, &tab, route_canvas, &route);
    tab.down = true;
    cui_dispatch_input(ui, &tab, route_canvas, &route);
    CHECK(cui_focused_id(ui) == route.canvas && cui_focus_visible(ui, route.canvas));
    CHECK(cui_component_has_input(ui, route.canvas));

    const cui_input_event enter = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_ENTER, .down = true };
    const cui_input_event text = { .kind = CUI_INPUT_TEXT, .text = "a" };
    cui_dispatch_input(ui, &enter, route_canvas, &route);
    cui_dispatch_input(ui, &text, route_canvas, &route);
    CHECK(route.key_calls == 1 && route.text_calls == 1);
    CHECK(cui_key_down(ui, CUI_KEY_ENTER) && !cui_key_action_down(ui, CUI_KEY_ENTER));
    CHECK(!cui_key_pressed(ui, CUI_KEY_ENTER));
    cui_push_disabled(ui, true);
    cui_canvas_ex(ui, "canvas", CUI_PX(100), CUI_PX(80), NULL, NULL, 0, &opts);
    cui_request_component_focus(ui, route.canvas);
    cui_pop_disabled(ui);
    cui_end_frame(ui);
    CHECK(!cui_component_has_input(ui, route.canvas) && cui_focused_id(ui) == 0);
    cui_input_focus(ui, false);
    cui_input_focus(ui, true);
}

static void test_ctrl_tab_release(cui_ctx *ui) {
    cui_begin_frame(ui, 0);
    cui_button(ui, "First");
    cui_id first = cui_last_id(ui);
    cui_button(ui, "Second");
    cui_id second = cui_last_id(ui);
    cui_end_frame(ui);

    cui_begin_frame(ui, 0);
    cui_input_event tab = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_TAB, .down = true };
    cui_dispatch_input(ui, &tab, NULL, NULL);
    CHECK(cui_focused_id(ui) == first);
    tab.down = false;
    cui_dispatch_input(ui, &tab, NULL, NULL);

    tab.mods = CUI_MOD_CTRL;
    tab.down = true;
    cui_dispatch_input(ui, &tab, NULL, NULL);
    tab.down = false;
    cui_dispatch_input(ui, &tab, NULL, NULL);
    CHECK(cui_focused_id(ui) == first && cui_key_pressed(ui, CUI_KEY_TAB));

    const cui_input_event ctrl_release = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_NONE };
    cui_dispatch_input(ui, &ctrl_release, NULL, NULL);
    CHECK(cui_focused_id(ui) == first && cui_key_pressed(ui, CUI_KEY_TAB));

    const cui_input_event key = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_A, .down = true };
    cui_dispatch_input(ui, &key, NULL, NULL);
    CHECK(cui_focused_id(ui) == first && cui_key_pressed(ui, CUI_KEY_A));

    tab.mods = 0;
    tab.down = true;
    cui_dispatch_input(ui, &tab, NULL, NULL);
    CHECK(cui_focused_id(ui) == second);
    cui_end_frame(ui);
    cui_input_focus(ui, false);
    cui_input_focus(ui, true);
}

static cui_id submit_modal_canvas(cui_ctx *ui, bool show_dialog, bool open_cover) {
    cui_button(ui, "Page anchor");
    if (cui_popover_begin(ui, "Page popover", NULL)) {
        cui_button(ui, "Page popover button");
        cui_popover_end(ui);
    }
    const cui_dialog_opts dialog = { .persistent = true, .no_close_button = true };
    if (!show_dialog || !cui_dialog_begin(ui, "Dialog", &show_dialog, &dialog)) return 0;
    const cui_canvas_opts canvas = { .focusable = true, .component_input = true };
    cui_canvas_ex(ui, "Canvas", CUI_PX(100), CUI_PX(40), NULL, NULL, 0, &canvas);
    cui_id id = cui_last_id(ui);
    if (open_cover) cui_popover_open(ui, "Dialog popover");
    if (cui_popover_begin(ui, "Dialog popover", NULL)) {
        cui_button(ui, "Dialog popover button");
        cui_popover_end(ui);
    }
    cui_dialog_end(ui);
    return id;
}

static void test_modal_canvas_with_popovers(cui_ctx *ui) {
    cui_begin_frame(ui, 1.0f / 60);
    cui_popover_open(ui, "Page popover");
    submit_modal_canvas(ui, false, false);
    cui_end_frame(ui);

    cui_begin_frame(ui, 1.0f / 60);
    canvas_route route = { .canvas = submit_modal_canvas(ui, true, false) };
    cui_request_component_focus(ui, route.canvas);
    cui_end_frame(ui);
    CHECK(cui_popover_is_open(ui, "Page popover"));
    CHECK(route.canvas && cui_focused_id(ui) == route.canvas);
    CHECK(cui_component_has_input(ui, route.canvas));

    cui_begin_frame(ui, 1.0f / 60);
    CHECK(cui_component_has_input(ui, route.canvas));
    const cui_input_event text = { .kind = CUI_INPUT_TEXT, .text = "a" };
    cui_dispatch_input(ui, &text, route_canvas, &route);
    CHECK(route.text_calls == 1);
    submit_modal_canvas(ui, true, true);
    cui_end_frame(ui);
    CHECK(cui_focused_id(ui) == route.canvas && !cui_component_has_input(ui, route.canvas));

    cui_begin_frame(ui, 1.0f / 60);
    CHECK(!cui_component_has_input(ui, route.canvas));
    cui_dispatch_input(ui, &text, route_canvas, &route);
    CHECK(route.text_calls == 1);
    cui_end_frame(ui);
}

static void platform_cursor(void *user, cui_cursor cursor) {
    *(cui_cursor *)user = cursor;
}

static void paint_resize_cursor(cui_ctx *ui, cui_rect rect, void *user) {
    (void)rect;
    (void)user;
    cui_set_cursor(ui, CUI_CURSOR_RESIZE_EW);
}

static void test_cursor(cui_ctx *ui) {
    cui_cursor current = CUI_CURSOR_ARROW;
    cui_set_platform(ui, &(cui_platform_iface){ .user = &current, .set_cursor = platform_cursor });
    cui_begin_frame(ui, 0);
    cui_set_cursor(ui, CUI_CURSOR_HAND);
    CHECK(cui_get_cursor(ui) == CUI_CURSOR_HAND);
    cui_canvas(ui, "grip", CUI_PX(40), CUI_PX(40), paint_resize_cursor, NULL, 0);
    cui_end_frame(ui);
    CHECK(current == CUI_CURSOR_RESIZE_EW && cui_get_cursor(ui) == current);
    cui_begin_frame(ui, 0);
    cui_end_frame(ui);
    CHECK(current == CUI_CURSOR_ARROW);
    cui_set_platform(ui, NULL);
}

/* a press taken: what is built after it does not see it (a search clears, the dialog it is in stays open) */
static void test_key_take(cui_ctx *ui) {
    bool open = true;
    for (int i = 0; i < 2; i++) {
        const cui_input_event esc = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_ESCAPE, .down = true };
        const cui_input_event up = { .kind = CUI_INPUT_KEY, .key = CUI_KEY_ESCAPE };
        cui_begin_frame(ui, 1.0f / 60);
        if (cui_modal_begin(ui, "Taken", &open, NULL)) cui_modal_end(ui);
        cui_end_frame(ui);
        cui_begin_frame(ui, 1.0f / 60);
        cui_dispatch_input(ui, &esc, NULL, NULL);
        if (i == 0) {   /* the first Escape is the search's */
            CHECK(cui_key_take(ui, CUI_KEY_ESCAPE));
            CHECK(!cui_key_take(ui, CUI_KEY_ESCAPE) && !cui_key_pressed(ui, CUI_KEY_ESCAPE));
        }
        if (cui_modal_begin(ui, "Taken", &open, NULL)) cui_modal_end(ui);
        cui_dispatch_input(ui, &up, NULL, NULL);
        cui_end_frame(ui);
        CHECK(open == (i == 0));
    }
    for (int i = 0; i < 60; i++) { cui_begin_frame(ui, 1.0f / 30); if (cui_modal_begin(ui, "Taken", &open, NULL)) cui_modal_end(ui); cui_end_frame(ui); }
}

/* whether anybody can see the window: told by the host, true until then */
static void test_visible(cui_ctx *ui) {
    CHECK(cui_window_visible(ui));
    cui_input_focus(ui, false);
    CHECK(cui_window_visible(ui));   /* beside the window in use */
    for (int i = 0; i < 4; i++) { cui_begin_frame(ui, 1.0f / 60); cui_end_frame(ui); }
    CHECK(!cui_needs_redraw(ui));
    cui_input_visible(ui, true);
    CHECK(!cui_needs_redraw(ui));    /* no news, no frame */
    cui_input_visible(ui, false);
    CHECK(!cui_window_visible(ui) && cui_needs_redraw(ui));
    cui_input_visible(ui, true);
    CHECK(cui_window_visible(ui));
    cui_input_visible(ui, false);
    cui_input_focus(ui, true);
    CHECK(cui_window_visible(ui));   /* with the focus it is seen */
}

/* the caret blinks (a frame every half second) only while the window has the focus */
static void test_caret_rests(cui_ctx *ui) {
    static char text[32] = "abc";
    cui_input_focus(ui, true);
    for (int i = 0; i < 90; i++) {
        if (i == 2) { cui_input_mouse_move(ui, 20, 12); cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true); }
        if (i == 3) { cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); cui_input_mouse_leave(ui); }
        cui_begin_frame(ui, 1.0f / 60);
        cui_input(ui, "field", text, sizeof text);
        cui_end_frame(ui);
    }
    float with = cui_next_wakeup(ui);
    CHECK(with > 0 && with <= 0.54f);
    cui_input_focus(ui, false);
    for (int i = 0; i < 90; i++) {
        cui_begin_frame(ui, 1.0f / 60);
        cui_input(ui, "field", text, sizeof text);
        cui_end_frame(ui);
    }
    CHECK(cui_next_wakeup(ui) < 0 && !cui_needs_redraw(ui));
    cui_input_focus(ui, true);
}

typedef struct {
    int count;
    bool consume;
    char last[320];
} text_observer;

static bool observe_text(cui_ctx *ui, const cui_input_event *event, void *user) {
    (void)ui;
    text_observer *o = user;
    if (event->kind != CUI_INPUT_TEXT) return false;
    o->count++;
    if (event->text) {
        size_t n = strlen(event->text);
        if (n >= sizeof o->last) n = sizeof o->last - 1;
        memcpy(o->last, event->text, n);
        o->last[n] = 0;
    } else {
        o->last[0] = 0;
    }
    return o->consume;
}

static void test_text_control_filtering(cui_ctx *ui) {
    text_observer o = {0};
    /* Settle any pending animation/redraw before testing idle control chars. */
    for (int i = 0; i < 6; i++) {
        cui_begin_frame(ui, 1.0f / 60);
        cui_end_frame(ui);
    }
    CHECK(!cui_needs_redraw(ui));

    cui_set_input_hook(ui, observe_text, &o);
    /* Control-only and empty strings must not invoke the hook or poke redraw. */
    static const char *const ignored[] = { "", "\r", "\n", "\t", "\b", "\x1b", "\x7f", "\x01\x1f\r\n" };
    for (size_t i = 0; i < sizeof ignored / sizeof ignored[0]; i++) {
        o.consume = false;
        cui_input_text(ui, ignored[i]);
        o.consume = true;
        cui_input_text(ui, ignored[i]);
    }
    cui_input_text(ui, NULL);
    CHECK(o.count == 0);
    CHECK(!cui_needs_redraw(ui));

    /* Mixed strings deliver filtered UTF-8 text to the hook, with control chars stripped. */
    o.consume = true;
    cui_input_text(ui, "a\rb\tc\x7f");
    CHECK(o.count == 1 && strcmp(o.last, "abc") == 0);
    cui_input_text(ui, "\x1b" "\xc3\xa9" "\n" "\xd8\xb3");
    CHECK(o.count == 2 && strcmp(o.last, "\xc3\xa9" "\xd8\xb3") == 0);

    /* Every byte above 127 arrives unchanged: C1 controls, invalid UTF-8, and a character
     * split across two calls. */
    static const char *const kept[] = { "\xc2\x85" "x", "\xff\xfe" "x", "\xe2\x82", "\xac" };
    for (size_t i = 0; i < sizeof kept / sizeof kept[0]; i++) {
        o.count = 0;
        cui_input_text(ui, kept[i]);
        CHECK(o.count == 1 && strcmp(o.last, kept[i]) == 0);
    }
    o.count = 2;

    /* 255 bytes, the most a text field takes in one frame, and one more: the hook gets both whole. */
    char mix_255[260];
    mix_255[0] = '\r';
    memset(mix_255 + 1, 'a', 255);
    mix_255[256] = '\n';
    mix_255[257] = 0;
    cui_input_text(ui, mix_255);
    CHECK(o.count == 3 && strlen(o.last) == 255 && o.last[0] == 'a' && o.last[254] == 'a');

    char mix_256[260];
    mix_256[0] = '\r';
    memset(mix_256 + 1, 'b', 256);
    mix_256[257] = '\n';
    mix_256[258] = 0;
    cui_input_text(ui, mix_256);
    CHECK(o.count == 4 && strlen(o.last) == 256 && o.last[0] == 'b' && o.last[255] == 'b');

    /* Strings longer than ui->text_in (256 bytes) reach the hook intact (fast and filtered paths). */
    char long_clean[301];
    memset(long_clean, 'y', 300);
    long_clean[300] = 0;
    cui_input_text(ui, long_clean);
    CHECK(o.count == 5 && strlen(o.last) == 300 && o.last[0] == 'y' && o.last[299] == 'y');

    char long_mixed[310];
    size_t pos = 0;
    for (int i = 0; i < 300; i++) {
        if (i % 60 == 0) long_mixed[pos++] = '\r';
        long_mixed[pos++] = 'x';
    }
    long_mixed[pos] = 0;
    cui_input_text(ui, long_mixed);
    CHECK(o.count == 6 && strlen(o.last) == 300 && o.last[0] == 'x' && o.last[299] == 'x');

    /* Non-consuming hook with oversized clean and mixed strings drops text_in safely without redraw poke. */
    for (int i = 0; i < 6; i++) {
        cui_begin_frame(ui, 1.0f / 60);
        cui_end_frame(ui);
    }
    CHECK(!cui_needs_redraw(ui));
    o.consume = false;
    cui_input_text(ui, long_clean);
    CHECK(o.count == 7 && strlen(o.last) == 300 && !cui_needs_redraw(ui));
    cui_input_text(ui, long_mixed);
    CHECK(o.count == 8 && strlen(o.last) == 300 && !cui_needs_redraw(ui));

    /* Non-consuming hook lets filtered text flow into a focused text field; consuming stops it. */
    char buf[300] = "";
    const cui_input_opts input_opts = { .autofocus = true };
    cui_begin_frame(ui, 1.0f / 60);
    cui_input_ex(ui, "filter_test", buf, sizeof buf, &input_opts);
    cui_end_frame(ui);
    cui_begin_frame(ui, 1.0f / 60);
    cui_input_ex(ui, "filter_test", buf, sizeof buf, &input_opts);
    cui_end_frame(ui);

    o.consume = false;
    cui_input_text(ui, "h\ri\x7f");
    CHECK(o.count == 9 && strcmp(o.last, "hi") == 0);
    o.consume = true;
    cui_input_text(ui, "n\ro");
    CHECK(o.count == 10 && strcmp(o.last, "no") == 0);
    cui_begin_frame(ui, 1.0f / 60);
    cui_input_ex(ui, "filter_test", buf, sizeof buf, &input_opts);
    cui_end_frame(ui);
    CHECK(strcmp(buf, "hi") == 0);

    /* Unregister hook and verify oversized legacy input drops safely without corrupting buf. */
    cui_set_input_hook(ui, NULL, NULL);
    cui_input_text(ui, long_mixed);
    cui_begin_frame(ui, 1.0f / 60);
    cui_input_ex(ui, "filter_test", buf, sizeof buf, &input_opts);
    cui_end_frame(ui);
    CHECK(strcmp(buf, "hi") == 0);
    /* Only the kept bytes count toward the 255 that fit in one frame. */
    cui_input_text(ui, mix_255);
    cui_begin_frame(ui, 1.0f / 60);
    cui_input_ex(ui, "filter_test", buf, sizeof buf, &input_opts);
    cui_end_frame(ui);
    CHECK(strlen(buf) == 257 && buf[2] == 'a' && buf[256] == 'a');
}

/* IME document mirror from the core side: cui_input_replace / cui_input_selection apply to
 * the focused field on the next frame, and set_edit_doc receives a document copy per frame. */
static char ime_doc[256];
static int ime_sel_a, ime_sel_b, ime_calls;
static bool ime_password;
static const char *ime_last;
static void ime_set_doc(void *user, const char *utf8, int start_cp, int end_cp, bool password, const void *edit) {
    (void)user; (void)edit;
    ime_last = utf8;
    if (utf8) { snprintf(ime_doc, sizeof ime_doc, "%s", utf8); ime_sel_a = start_cp; ime_sel_b = end_cp; }
    ime_password = password;
    ime_calls++;
}

static void test_ime_mirror(cui_ctx *ui) {
    static const cui_platform_iface pi = { .set_edit_doc = ime_set_doc };
    cui_set_platform(ui, &pi);
    char buf[64] = "hel lo";
    cui_begin_frame(ui, 0);
    cui_input_ex(ui, "field", buf, sizeof buf, NULL);
    cui_end_frame(ui);
    cui_rect field = cui_get_rect(ui, cui_make_id(ui, "field"));
    CHECK(field.w > 10);
    cui_input_mouse_move(ui, field.x + 10, field.y + field.h / 2);
    cui_begin_frame(ui, 0); cui_input_ex(ui, "field", buf, sizeof buf, NULL); cui_end_frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    cui_begin_frame(ui, 0); cui_input_ex(ui, "field", buf, sizeof buf, NULL); cui_end_frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    cui_begin_frame(ui, 0); cui_input_ex(ui, "field", buf, sizeof buf, NULL); cui_end_frame(ui);
    CHECK(cui_wants_keyboard(ui));
    CHECK(ime_calls >= 2 && ime_last && !strcmp(ime_doc, "hel lo"));

    /* the IME rewrote the document through sync() (delete 6 cps at 0, insert "hello") */
    cui_input_replace(ui, 0, 6, "hello");
    cui_begin_frame(ui, 0); cui_input_ex(ui, "field", buf, sizeof buf, NULL); cui_end_frame(ui);
    CHECK(!strcmp(buf, "hello"));

    /* caret report: select code points 2..5 (a caret report uses start == end) */
    cui_input_selection(ui, 2, 5);
    cui_begin_frame(ui, 0); cui_input_ex(ui, "field", buf, sizeof buf, NULL); cui_end_frame(ui);
    CHECK(ime_sel_a == 2 && ime_sel_b == 5 && !strcmp(ime_doc, "hello"));

    /* with nothing pending the document keeps mirroring: the hook runs every
     * frame, even when nothing changed */
    int before_calls = ime_calls;
    cui_begin_frame(ui, 0); cui_input_ex(ui, "field", buf, sizeof buf, NULL); cui_end_frame(ui);
    CHECK(ime_calls == before_calls + 1);
    CHECK(ime_last && !strcmp(ime_doc, "hello"));
    CHECK(!ime_password);

    /* a password field mirrors a same-length placeholder: real characters
     * never reach the IME, offsets stay in step */
    char pw[64] = "";
    cui_begin_frame(ui, 0); cui_input_ex(ui, "pw", pw, sizeof pw, &(cui_input_opts){ .password = true }); cui_end_frame(ui);
    cui_rect pwr = cui_get_rect(ui, cui_make_id(ui, "pw"));
    cui_input_mouse_move(ui, pwr.x + 10, pwr.y + pwr.h / 2);
    cui_begin_frame(ui, 0); cui_input_ex(ui, "pw", pw, sizeof pw, &(cui_input_opts){ .password = true }); cui_end_frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
    cui_begin_frame(ui, 0); cui_input_ex(ui, "pw", pw, sizeof pw, &(cui_input_opts){ .password = true }); cui_end_frame(ui);
    cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
    /* type three characters through the IME path */
    cui_input_replace(ui, 0, 0, "abc");
    cui_begin_frame(ui, 0); cui_input_ex(ui, "pw", pw, sizeof pw, &(cui_input_opts){ .password = true }); cui_end_frame(ui);
    CHECK(!strcmp(pw, "abc"));
    CHECK(ime_password);
    CHECK(!strcmp(ime_doc, "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2"));
    CHECK(ime_sel_a == 3 && ime_sel_b == 3);

    /* insert with the caret in the MIDDLE: the placeholder counts the whole
     * buffer, not just what precedes the caret, and the caret lands after the
     * inserted character */
    cui_input_replace(ui, 1, 0, "X");
    cui_begin_frame(ui, 0); cui_input_ex(ui, "pw", pw, sizeof pw, &(cui_input_opts){ .password = true }); cui_end_frame(ui);
    CHECK(!strcmp(pw, "aXbc"));
    CHECK(!strcmp(ime_doc, "\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2\xe2\x80\xa2"));
    CHECK(ime_sel_a == 2 && ime_sel_b == 2);
    cui_set_platform(ui, NULL);
}

int main(void) {
    cui_sw_renderer *sw = cui_sw_create();
    cui_ctx *ui = cui_create(&(cui_ctx_desc){ .renderer = cui_sw_iface(sw) });
    cui_set_viewport(ui, 200, 160, 1);
    test_pointer_observer(ui);
    test_canvas_dispatch(ui);
    test_tab_then_input(ui);
    test_ime_mirror(ui);
    test_cursor(ui);
    test_ctrl_tab_release(ui);
    test_key_take(ui);
    test_modal_canvas_with_popovers(ui);
    test_visible(ui);
    test_caret_rests(ui);
    test_text_control_filtering(ui);
    cui_destroy(ui);
    cui_sw_destroy(sw);
    printf("%d component input checks, %d failed\n", checks, failed);
    return failed ? 1 : 0;
}
