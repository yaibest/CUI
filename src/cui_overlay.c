/* Floating layers: popovers, dropdown and context menus, select and
 * combobox, dialogs, sheets, toasts, tooltips, calendar and date picker,
 * color picker and the command palette. */
#include "cui_internal.h"

int cui__text_field(cui_ctx *ui, cui_id id, char *buf, size_t cap, const cui_input_opts *o, bool multiline, int style, const char *search_icon);
void cui__paint_focus_ring_node(cui_ctx *ui, cui_node *n, void *data);

/* ------------------------------------------------------------------------ */
/* Popup bookkeeping                                                        */
/* ------------------------------------------------------------------------ */



cui_popup *cui__popup_get(cui_ctx *ui, cui_id id, bool create) {
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].id == id) return &ui->popups[i];
    if (!create) return NULL;
    /* reuse a slot that is closed and finished animating */
    for (int i = 0; i < ui->popup_count; i++) {
        cui_popup *p = &ui->popups[i];
        if (!p->open && p->s.x <= 0.001f && ui->frame - p->last_frame > 2) { memset(p, 0, sizeof *p); p->id = id; return p; }
    }
    if (ui->popup_count >= 32) return NULL;
    cui_popup *p = &ui->popups[ui->popup_count++];
    memset(p, 0, sizeof *p);
    p->id = id;
    return p;
}

void cui__popup_set(cui_ctx *ui, cui_id id, bool open) {
    cui_popup *p = cui__popup_get(ui, id, true);
    if (!p) return;
    if (open && !p->open) {
        p->opened_frame = ui->frame;
        p->z = 1000 + ++ui->layer_seq;
        cui__menu_nav *nav = cui_state(ui, id ^ 0x4E4156u, sizeof *nav);
        nav->highlight = -1;
        nav->keyboard = false;
        nav->reveal = false;
        nav->reveal_frame = 0;
    }
    p->open = open;
}

void cui__close_all_popups(cui_ctx *ui) {
    for (int i = 0; i < ui->popup_count; i++) ui->popups[i].open = false;
}

void cui__close_popups_on_blur(cui_ctx *ui) {
    for (int i = 0; i < ui->popup_count; i++) if (!ui->popups[i].keep_open) ui->popups[i].open = false;
}

void cui_popover_keep_open(cui_ctx *ui, const char *id, bool keep) {
    cui_popup *p = cui__popup_get(ui, cui_make_id(ui, id), true);
    if (p) p->keep_open = keep;
}

static bool cui__popup_is_topmost(cui_ctx *ui, cui_popup *me) {
    for (int i = 0; i < ui->popup_count; i++) {
        cui_popup *p = &ui->popups[i];
        if (p != me && p->open && p->opened_frame > me->opened_frame) return false;
    }
    return ui->dialog_depth == 0 || true;
}

static bool cui__layer_is_open_popup_after(cui_ctx *ui, cui_id layer, cui_popup *me) {
    for (int i = 0; i < ui->popup_count; i++) {
        cui_popup *p = &ui->popups[i];
        if (p->id == layer && p->open && p->opened_frame >= me->opened_frame) return true;
    }
    return false;
}

/* the layer is a popover opened from popover `id` (built inside it), or from one opened from that, and so on */
static bool cui__layer_is_inside_popup(cui_ctx *ui, cui_id layer, cui_id id) {
    for (int depth = 0; depth < 8 && layer && layer != id; depth++) {
        cui_id up = 0;
        for (int i = 0; i < ui->popup_count; i++)
            if (ui->popups[i].id == layer && ui->popups[i].open) { up = ui->popups[i].parent_layer; break; }
        layer = up;
    }
    return layer && layer == id;
}

/** The popup that a popover name refers to. A name that no popup has in the current ID scope
 * can name the popover whose block is being built, or one around it, by the name it began with. */
static cui_id cui__popover_name_id(cui_ctx *ui, const char *name) {
    cui_id id = cui_make_id(ui, name);
    if (cui__popup_get(ui, id, false)) return id;
    for (int i = ui->pb_depth - 1; i >= 0; i--) {
        const cui__popup_build *b = &ui->pb_stack[i];
        if (cui__make_id_at(ui, name, b->id_depth) == b->id) return b->id;
    }
    return id;
}

/** Opens the popover named id in the current scope, so a block can open a child of the same name. */
void cui_popover_open(cui_ctx *ui, const char *id) { cui__popup_set(ui, cui_make_id(ui, id), true); }
void cui_popover_close(cui_ctx *ui, const char *id) { cui__popup_set(ui, cui__popover_name_id(ui, id), false); }
/** Opens the popover named id if it is closed and closes it if it is open. */
void cui_popover_toggle(cui_ctx *ui, const char *id) {
    cui_id pid = cui__popover_name_id(ui, id);
    cui_popup *p = cui__popup_get(ui, pid, true);
    if (p) cui__popup_set(ui, pid, !p->open);
}
/** Whether the popover named id is open. */
bool cui_popover_is_open(cui_ctx *ui, const char *id) {
    cui_popup *p = cui__popup_get(ui, cui__popover_name_id(ui, id), false);
    return p && p->open;
}

static void cui__panel_style(cui_ctx *ui, cui_node *n, float pad, bool menu) {
    const cui_menu_look *ml = &ui->theme.menu;
    n->bg = menu && ml->bg.a ? ml->bg : CUI_C(ui, SURFACE_RAISED);
    n->border = 1;
    n->border_color = cui__float_edge(ui, 0.07f);
    n->radius = CUI_CORNERS(menu && ml->radius > 0 ? ml->radius : ui->theme.radius_panel);
    n->elevation = CUI_ELEVATION_FLOATING;
    n->elevation_alpha = 1;
    n->pad[0] = n->pad[1] = n->pad[2] = n->pad[3] = pad;
}

/** Begins the panel of popup id beside anchor, handles Escape and presses outside, and opens the
 * block's id scope. Returns false when the popup is closed and has finished its exit. menu_scroll
 * puts the rows of a menu in a scroll area; a menu with a list of its own that scrolls goes without. */
bool cui__popup_begin_ex(cui_ctx *ui, cui_id id, cui_id anchor, int placement, float width, float pad, float gap, bool menu, bool menu_scroll) {
    cui_popup *p = cui__popup_get(ui, id, false);
    if (!p) return false;
    p->last_frame = ui->frame;
    p->parent_layer = ui->current_layer;
    if (p->open && cui__popup_is_topmost(ui, p) && cui_key_pressed(ui, CUI_KEY_ESCAPE)) { p->open = false; ui->kpressed[CUI_KEY_ESCAPE] = 0; }
    if (p->open && p->hover) {   /* a hover card: stays while the pointer is on its anchor, on it or on a popover opened from it, closes a moment after it leaves them */
        bool over_anchor = p->fixed_anchor && ui->mx >= p->anchor_rect.x && ui->mx < p->anchor_rect.x + p->anchor_rect.w
                        && ui->my >= p->anchor_rect.y && ui->my < p->anchor_rect.y + p->anchor_rect.h;
        if (over_anchor || cui__layer_is_inside_popup(ui, ui->hot_layer, id)) p->out_since = 0;   /* (on a card opened from it: still on it) */
        else if (p->out_since <= 0) p->out_since = ui->time;
        else if (ui->time - p->out_since > 0.25) p->open = false;
        if (p->open && p->out_since > 0) cui__wakeup_after(ui, 0.27f);
    } else if (p->open) {
        if (ui->mpressed[0] || ui->mpressed[1]) {
            bool inside = ui->hot_layer == id || cui__layer_is_open_popup_after(ui, ui->hot_layer, p);
            /* a press on a dropdown's own button toggles it there; a context menu's anchor is the whole part
             * right-clicked (an editor, a list), and a press anywhere on it is outside the menu */
            bool on_anchor = ui->hot && ((ui->hot == anchor && !p->at_mouse) || ui->hot == p->trigger);
            if (!inside && !on_anchor && ui->frame > p->opened_frame) p->open = false;
        }
    }
    float target = p->open ? 1.0f : 0.0f;
    if (menu && ui->theme.menu.instant && !p->motion) { p->s.x = target; p->s.v = 0; }   /* a system menu's answer: no motion */
    else if (p->open) cui__spring(ui, &p->s, target, CUI__SPRING_ENTER);
    else cui__spring(ui, &p->s, target, CUI__SPRING_EXIT);
    if (!p->open && p->s.x <= 0.01f) { p->s.x = 0; p->s.v = 0; return false; }
    float t = cui__clampf(p->s.x, 0, 1);
    p->anchor = anchor;
    int z = p->z ? p->z : 1000 + ++ui->layer_seq;
    p->z = z;
    int root;
    if (p->at_mouse) {
        root = cui__float_begin(ui, id, z, 0, CUI__PLACE_POINT, 0);
        ui->nodes[root].fx = p->mouse.x;
        ui->nodes[root].fy = p->mouse.y;
    } else {
        root = cui__float_begin(ui, id, z, anchor, placement, 6);
    }
    cui_node *n = &ui->nodes[root];
    if (menu && ui->theme.menu.pad > 0) pad = ui->theme.menu.pad;
    cui__panel_style(ui, n, pad, menu);
    if (p->border.a) n->border_color = p->border;   /* cui_popover_opts.border: a level's color on a problem's card */
    n->gap = gap;
    n->flags |= CUI_NF_HIT_OPAQUE | CUI_NF_CLIP;   /* what does not fit stays inside the card */
    if (width > 0) n->w = CUI_PX(width);
    else if (!p->at_mouse && anchor && cui__has_prev_rect(ui, anchor)) n->min_w = cui__prev_rect(ui, anchor).w;   /* at the pointer (a context menu): as wide as its items */
    n->min_w = CUI_MAX(n->min_w, menu ? (ui->theme.menu.min_w > 0 ? ui->theme.menu.min_w : 180.0f) : 0.0f);
    n->max_h = menu ? CUI_MAX(1.0f, ui->vh - 2.0f * CUI__FLOAT_MARGIN) : 420;
    if (menu && ui->theme.menu.max_h > 0) n->max_h = CUI_MIN(n->max_h, ui->theme.menu.max_h);
    n->opacity = t;
    n->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
    bool up = placement >= CUI_PLACE_TOP_START && placement <= CUI_PLACE_TOP_END;
    n->ty = (1.0f - t) * (up ? 6.0f : -6.0f);
    cui__popup_build *b = &ui->pb_stack[ui->pb_depth < 16 ? ui->pb_depth : 15];
    if (ui->pb_depth < 16) ui->pb_depth++;
    b->id = id;
    b->scroll_id = 0;
    b->reveal_id = 0;
    b->menu = menu;
    b->item_index = 0;
    b->disabled_pushed = !p->open;
    b->id_depth = ui->id_depth;
    if (!p->open) cui_push_disabled(ui, true);
    cui_push_id_int(ui, (int)id);
    if (menu) {
        cui__menu_nav *nav = cui_state(ui, id ^ 0x4E4156u, sizeof *nav);
        if (p->open && p->opened_frame == ui->frame && !p->at_mouse && !nav->keyboard) nav->highlight = -1;   /* opened: nothing highlighted yet */
        nav->prev_item_count = nav->item_count;
        nav->item_count = 0;
        nav->prev_checks = nav->checks;   /* a check column only in a menu that has a tick (last frame's items) */
        nav->checks = false;
        if (p->open && cui__popup_is_topmost(ui, p) && nav->prev_item_count > 0) {
            bool down = cui_key_pressed(ui, CUI_KEY_DOWN), up_key = cui_key_pressed(ui, CUI_KEY_UP);
            if (down) nav->highlight = (nav->highlight + 1) % nav->prev_item_count;
            if (up_key) nav->highlight = nav->highlight <= 0 ? nav->prev_item_count - 1 : nav->highlight - 1;
            if (down || up_key) { nav->keyboard = nav->reveal = true; nav->reveal_frame = ui->frame; }
        }
        if (ui->scroll_dy != 0 || ui->scroll_dx != 0) nav->reveal = false;   /* the wheel wins */
        if (menu_scroll) {
            cui_id sid = id ^ CUI__MENU_SCROLL_SALT;
            if (p->open && p->opened_frame == ui->frame) {
                cui_scroll_state *ss = cui_state(ui, sid, sizeof *ss);
                memset(ss, 0, sizeof *ss);
            }
            cui_box sb;
            memset(&sb, 0, sizeof sb);
            sb.width = CUI_FILL;
            sb.height = CUI_FIT;
            sb.gap = gap;
            cui__scroll_begin_ex(ui, sid, &sb, false);
            b->scroll_id = sid;
            b->reveal_id = sid;
        }
    }
    return true;
}

bool cui__popup_begin(cui_ctx *ui, cui_id id, cui_id anchor, int placement, float width, float pad, float gap, bool menu) {
    return cui__popup_begin_ex(ui, id, anchor, placement, width, pad, gap, menu, menu);
}

void cui__popup_end(cui_ctx *ui) {
    if (ui->pb_depth <= 0) return;
    cui__popup_build *b = &ui->pb_stack[--ui->pb_depth];
    if (b->scroll_id) cui__scroll_end_ex(ui);
    cui_pop_id(ui);
    if (b->disabled_pushed) cui_pop_disabled(ui);
    cui__float_end(ui);
    if (b->menu) {
        cui__menu_nav *nav = cui_state(ui, b->id ^ 0x4E4156u, sizeof *nav);
        if (nav->reveal && ui->frame > nav->reveal_frame) nav->reveal = false;
    }
}

/* Keeps the row that the keys highlighted inside the scroll area of the menu being built. */
void cui__menu_reveal(cui_ctx *ui, const cui__menu_nav *nav, int index, cui_id row) {
    if (!nav || !nav->reveal || nav->highlight != index || ui->pb_depth <= 0) return;
    cui_id list = ui->pb_stack[ui->pb_depth - 1].reveal_id;
    if (!list) return;
    cui_scroll_state *ss = cui_state(ui, list, sizeof *ss);
    if (ss->content_h > ss->view_h + 0.5f) cui__scroll_reveal(ui, list, row);
}

/* The rectangle a popover is placed by, kept as the last-frame rectangle of an id of its own. */
void cui_popover_anchor(cui_ctx *ui, const char *id, cui_rect r) {
    cui_id pid = cui_make_id(ui, id);
    cui_popup *p = cui__popup_get(ui, pid, true);
    if (!p) return;
    cui_id at = pid ^ 0xA9C401u;
    cui__state_entry(ui, at)->rect = r;
    p->anchor = at;
    p->anchor_rect = r;   /* this frame's rectangle: a hover card reads it for the pointer */
    p->fixed_anchor = true;
}

bool cui_popover_begin(cui_ctx *ui, const char *id, const cui_popover_opts *o) {
    cui_popover_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id pid = cui_make_id(ui, id);
    if (!cui__popup_get(ui, pid, false)) return false;
    cui_popup *p = cui__popup_get(ui, pid, false);
    cui_id anchor = p->anchor ? p->anchor : ui->last_id;
    if (!p->fixed_anchor) {
        if (p->open && p->opened_frame == ui->frame) anchor = ui->last_id;
        if (!p->anchor || p->opened_frame + 1 >= ui->frame) p->anchor = ui->last_id;
    }
    anchor = p->anchor;
    p->motion = o->motion;
    p->hover = o->hover;
    p->border = o->border;
    bool shown = o->menu ? cui__popup_begin(ui, pid, anchor, o->placement, o->width, o->pad > 0 ? o->pad : 6, o->gap, true)
                         : cui__popup_begin(ui, pid, anchor, o->placement, o->width, o->pad > 0 ? o->pad : 16, o->gap > 0 ? o->gap : 10, false);
    if (shown && o->max_height > 0) {   /* the panel opened by cui__popup_begin is the current node; a menu's holds its scroll, which is */
        int panel = cui__current(ui);
        if (o->menu && ui->nodes[panel].parent >= 0) panel = ui->nodes[panel].parent;
        cui_node *n = &ui->nodes[panel];
        n->max_h = o->max_height;
    }
    if (shown && o->bare && !o->menu) {   /* the content is its own surface */
        cui_node *n = &ui->nodes[cui__current(ui)];
        n->bg = (cui_color){ 0 };
        n->border = 0;
        n->elevation = 0;
        n->elevation_alpha = 0;
        n->flags &= ~CUI_NF_CLIP;
    }
    return shown;
}

void cui_popover_end(cui_ctx *ui) { cui__popup_end(ui); }

/* ------------------------------------------------------------------------ */
/* Menus                                                                    */
/* ------------------------------------------------------------------------ */

bool cui_menu_begin(cui_ctx *ui, const char *label, const cui_menu_opts *o) {
    cui_menu_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id pid = cui_make_id(ui, label) ^ 0x3E40u;
    cui_popup *p = cui__popup_get(ui, pid, true);
    bool open = p && p->open;
    cui_button_opts bo;
    memset(&bo, 0, sizeof bo);
    bo.variant = o->variant;
    bo.icon = o->icon;
    bo.selected = open;
    bool clicked;
    if (o->icon_only) {
        bo.tooltip = label;
        clicked = cui_icon_button_ex(ui, o->icon ? o->icon : CUI_ICON_ELLIPSIS, &bo);
    } else {
        bo.icon_right = CUI_ICON_CHEVRON_DOWN;
        clicked = cui_button_ex(ui, label, &bo);
    }
    /* menu triggers answer presses with color, not scale: the menu anchors to them */
    ui->nodes[ui->last_node].scale = 1.0f;
    cui_id anchor = ui->last_id;
    bool key_activate = ui->focus == anchor && ui->focus_visible && (cui_key_pressed(ui, CUI_KEY_ENTER) || cui_key_pressed(ui, CUI_KEY_SPACE));
    if (clicked && p && !(p->open && key_activate)) {   /* Enter on an open menu picks the item */
        cui__popup_set(ui, pid, !p->open);
        p->at_mouse = false;
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        nav->highlight = key_activate ? 0 : -1;   /* opened by a click: nothing highlighted until the pointer or a key picks */
        nav->keyboard = key_activate;
    }
    if (p && !p->open && ui->focus == anchor && ui->focus_visible && cui_key_pressed(ui, CUI_KEY_DOWN)) cui__popup_set(ui, pid, true);
    return cui__popup_begin(ui, pid, anchor, o->placement, o->width, 6, 0, true);
}

void cui_menu_end(cui_ctx *ui) { cui__popup_end(ui); }

bool cui_context_menu_begin(cui_ctx *ui, const char *id) {
    cui_id pid = cui_make_id(ui, id) ^ 0xC7Cu;
    cui_id anchor = ui->last_id;
    if (anchor && ui->hot == anchor && ui->mpressed[CUI_MOUSE_RIGHT]) {
        cui__close_all_popups(ui);
        cui__popup_set(ui, pid, true);
        cui_popup *p = cui__popup_get(ui, pid, false);
        if (p) { p->at_mouse = true; p->mouse.x = ui->mx; p->mouse.y = ui->my; }
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        nav->highlight = -1;   /* nothing highlighted until the pointer or a key picks */
        nav->keyboard = false;
    }
    if (!cui__popup_get(ui, pid, false)) return false;
    return cui__popup_begin(ui, pid, anchor, CUI_PLACE_BOTTOM_START, 0, 6, 0, true);
}

void cui_context_menu_end(cui_ctx *ui) { cui__popup_end(ui); }

bool cui__menu_nav_lit(cui_ctx *ui, cui__menu_nav *nav, int index, cui_id id, bool hovered) {
    if (!nav) return false;
    if (hovered && (ui->mx != ui->pmx || ui->my != ui->pmy || !nav->keyboard)) { nav->highlight = index; nav->keyboard = false; }
    /* The pointer is on another part of this menu: an item after this one takes the highlight when
     * it is built, later in this frame, so this one gives it up now. Without this, moving down lit
     * the item left and the item entered in the same frame, and an instant menu (no tween asking
     * for another frame) kept both lit until the pointer moved again. Keys keep their item. */
    else if (nav->highlight == index && !nav->keyboard && ui->hot && ui->hot != id && ui->hot_layer == ui->current_layer) nav->highlight = -1;
    return nav->highlight == index;
}

cui_color cui__menu_highlight(cui_ctx *ui) { return ui->theme.menu.highlight.a ? ui->theme.menu.highlight : CUI_C(ui, ACTIVE); }

typedef struct { float hover; } cui__item_state;

void cui_menu_keep_check_column(cui_ctx *ui) {
    cui__popup_build *b = ui->pb_depth > 0 ? &ui->pb_stack[ui->pb_depth - 1] : NULL;
    if (!b) return;
    cui__menu_nav *nav = cui_state(ui, b->id ^ 0x4E4156u, sizeof *nav);
    nav->checks = true;
}

bool cui_menu_item_ex(cui_ctx *ui, const char *label, const cui_menu_item_opts *o) {
    cui_menu_item_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui__popup_build *b = ui->pb_depth > 0 ? &ui->pb_stack[ui->pb_depth - 1] : NULL;
    int index = b ? b->item_index++ : 0;
    cui__menu_nav *nav = b ? cui_state(ui, b->id ^ 0x4E4156u, sizeof *nav) : NULL;
    if (nav) nav->item_count++;
    if (nav && o->checked) nav->checks = true;
    cui_id id = cui_make_id(ui, label);
    bool disabled = o->disabled || cui_is_disabled(ui);
    cui_push_disabled(ui, o->disabled);
    cui_interact r = cui__interact(ui, id, 0);
    cui_pop_disabled(ui);
    bool hl = cui__menu_nav_lit(ui, nav, index, id, r.hovered) && !disabled;
    const cui_menu_look *ml = &ui->theme.menu;
    cui__menu_reveal(ui, nav, index, id);
    cui__item_state *st = cui_state(ui, id, sizeof *st);
    if (ml->instant) st->hover = hl ? 1.0f : 0.0f;
    else cui__tween(ui, &st->hover, hl ? 1.0f : 0.0f, CUI__T_HIGHLIGHT);
    float row_h = ml->row_h > 0 ? ml->row_h : 32.0f, item_pad = ml->item_pad > 0 ? ml->item_pad : 10.0f;
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 10;
    n->h = CUI_PX(row_h);
    n->pad[1] = item_pad; n->pad[3] = item_pad;
    n->w = CUI_FILL;
    n->self_align = CUI_ALIGN_STRETCH;
    n->radius = CUI_CORNERS(ml->item_radius > 0 ? ml->item_radius : CUI_MAX(6.0f, ui->theme.radius_panel - 6.0f));
    cui_color hover_bg = o->danger ? cui_alpha(CUI_C(ui, DANGER), 0.1f) : cui__menu_highlight(ui);
    n->bg = cui_alpha(hover_bg, st->hover);
    bool on_band = st->hover > 0.5f && ml->highlight_fg.a && !o->danger;   /* the highlight's own ink */
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, 0);
    if (r.hovered && !disabled) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    cui_color fg = o->danger ? CUI_C(ui, DANGER) : on_band ? ml->highlight_fg : CUI_C(ui, FOREGROUND);
    cui_color check = ml->check.a ? ml->check : CUI_C(ui, FOREGROUND), quiet = ml->quiet.a ? ml->quiet : CUI_C(ui, TEXT_MUTED);
    if (ml->check_left && (!nav || nav->prev_checks || nav->checks)) {   /* the check column: the tick, or room for one (menus with a tick) */
        if (o->checked) cui__icon_node(ui, CUI_ICON_CHECK, 14, on_band ? fg : check);
        else cui__leaf(ui, 0, CUI_PX(14), CUI_PX(14));
        ui->nodes[i].gap = 8;
    }
    if (o->icon) cui__icon_node(ui, o->icon, 16, o->danger || on_band ? fg : CUI_C(ui, TEXT_SECONDARY));
    else if (o->icon_paint) cui__paint_leaf(ui, CUI_PX(16), CUI_PX(16), o->icon_paint, o->icon_user, o->icon_user_size);
    float ts = o->text_size > 0 ? o->text_size : ml->text_size > 0 ? ml->text_size : ui->theme.text_body;
    if (o->text_size > 0) ui->nodes[i].h = CUI_PX(CUI_MAX(row_h, roundf(cui__fs(ui, ts)) + 20));
    int t = cui__text_node(ui, label, cui__display_len(label), o->font, cui__fs(ui, ts), fg, false);
    ui->nodes[t].line_height = 1.3f;
    ui->nodes[t].w = CUI_FILL;
    if (o->shortcut) {
        int s = cui__text_node(ui, o->shortcut, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), on_band ? cui_alpha(fg, 0.8f) : quiet, false);
        ui->nodes[s].line_height = 1.3f;
    }
    if (o->checked && !ml->check_left) cui__icon_node(ui, CUI_ICON_CHECK, ml->check.a ? 14 : 16, on_band ? fg : check);
    cui__close(ui);
    bool chosen = !disabled && (r.clicked || (hl && cui_key_pressed(ui, CUI_KEY_ENTER)));
    if (chosen) {
        cui__close_all_popups(ui);
        ui->kpressed[CUI_KEY_ENTER] = 0;
    }
    return chosen;
}

void cui_menu_separator(cui_ctx *ui) {
    const cui_menu_look *ml = &ui->theme.menu;
    int box = cui__node_new(ui, 0);
    float v = ml->separator_h > 1 ? floorf((ml->separator_h - 1) / 2) : 4, side = ml->item_pad > 0 ? ml->item_pad : 4;
    ui->nodes[box].pad[0] = v;
    ui->nodes[box].pad[2] = ml->separator_h > 1 ? ml->separator_h - 1 - v : 4;
    ui->nodes[box].pad[1] = ui->nodes[box].pad[3] = side;
    cui__open(ui, box);
    int l = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
    ui->nodes[l].bg = ui->theme.over.rule.a ? ui->theme.over.rule : CUI_C(ui, BORDER);
    cui__close(ui);
}

void cui_menu_label(cui_ctx *ui, const char *text) {
    int box = cui__node_new(ui, 0);
    const cui_menu_look *ml = &ui->theme.menu;
    ui->nodes[box].pad[0] = 8; ui->nodes[box].pad[2] = 4; ui->nodes[box].pad[3] = ml->item_pad > 0 ? ml->item_pad : 10;
    cui__open(ui, box);
    int t = cui__text_node(ui, text, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), ml->quiet.a ? ml->quiet : CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[t].line_height = 1.3f;
    cui__close(ui);
}

/* ------------------------------------------------------------------------ */
/* Select / combobox                                                        */
/* ------------------------------------------------------------------------ */

typedef struct { float hover, focus; char query[96]; } cui__select_state;

/* The search field hands the keyboard back to the trigger once the list is closed. */
static void cui__select_refocus(cui_ctx *ui, cui_id trigger, cui_id search, bool search_open, bool disabled) {
    if (ui->focus != search || search_open) return;
    ui->focus = disabled ? 0 : trigger;
    ui->edit = NULL;
}

/** Hand focus back to the trigger when its search editor is dismissed. */
bool cui_select_ex(cui_ctx *ui, const char *id_str, const char *const *items, int count, int *index, const cui_select_opts *o) {
    cui_select_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0x5E1Eu;
    cui__select_state *st = cui_state(ui, id, sizeof *st);
    cui_popup *p = cui__popup_get(ui, pid, true);
    bool disabled = o->disabled || cui_is_disabled(ui);
    cui_push_disabled(ui, disabled);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    cui_pop_disabled(ui);
    bool open = p && p->open;
    if (r.clicked && p && !(open && r.keyboard_activate)) {   /* Enter on an open list picks the item */
        cui__popup_set(ui, pid, !open);
        p->at_mouse = false;
        st->query[0] = 0;
        if (!open) {
            cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
            nav->highlight = *index;
            nav->keyboard = r.keyboard_activate;   /* (a click highlights nothing yet) */
            if (r.keyboard_activate) ui->kpressed[CUI_KEY_ENTER] = 0;   /* the Enter that opens the list does not also pick */
        }
    }
    if (p && !p->open && r.focus_visible && (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP))) {
        cui__popup_set(ui, pid, true);
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        nav->highlight = *index;
        nav->keyboard = true;
        ui->kpressed[CUI_KEY_DOWN] = ui->kpressed[CUI_KEY_UP] = 0;   /* the key opened the list; it does not also move the highlight */
    }
    open = p && p->open;
    cui__tween(ui, &st->hover, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    cui__tween(ui, &st->focus, (r.focus_visible || open) ? 1.0f : 0.0f, CUI__T_FOCUS);
    int old = *index;
    int col = -1;
    if (o->label) {
        col = cui__node_new(ui, 0);
        ui->nodes[col].gap = 6;
        ui->nodes[col].w = o->width.kind ? o->width : CUI_FILL;
        cui__open(ui, col);
        cui__field_label(ui, o->label);
    }
    float h = cui__control_height(ui, CUI_SIZE_MD);
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
    n->h = CUI_PX(h);
    if (col >= 0) n->w = CUI_FILL; else cui__soft_width(n, o->width, 220);
    n->pad[1] = CUI__FIELD_PAD_ICON; n->pad[3] = CUI__FIELD_PAD;
    n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    n->bg = CUI_C(ui, SURFACE);
    n->border = 1;
    cui_color border = cui__control_edge(ui, st->hover);
    n->border_color = cui_mix(border, cui__edge_on(ui), open ? 1.0f : 0.0f);
    n->opacity = disabled ? CUI__DISABLED : 1.0f;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    bool has = *index >= 0 && *index < count;
    if (has && o->icons && o->icons[*index]) cui__icon_node(ui, o->icons[*index], 16, CUI_C(ui, TEXT_SECONDARY));
    const char *shown = has ? items[*index] : (o->placeholder ? o->placeholder : "Select");
    int t = cui__text_node(ui, shown, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), has ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[t].line_height = 1.3f;
    ui->nodes[t].w = CUI_FILL;
    cui__icon_node(ui, CUI_ICON_CHEVRONS_UP_DOWN, 16, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
    if (r.focus_visible) {
        float *fa = cui__frame_alloc(ui, sizeof(float));
        *fa = 1;
        ui->nodes[i].paint_data = fa;
        ui->nodes[i].paint = cui__paint_focus_ring_node;
        ui->nodes[i].flags |= CUI_NF_PAINT_AFTER;
    }
    if (col >= 0) cui__close(ui);
    ui->last_id = id;

    cui_push_id_int(ui, (int)pid);
    cui_id sid = cui_make_id(ui, "#q");
    cui_pop_id(ui);
    bool building = cui__popup_begin_ex(ui, pid, id, CUI_PLACE_BOTTOM_START, 0, 6, 0, true, false);
    /* Esc or a click outside closed it just now: refocus before the field is built,
     * because while the list animates out the field is disabled and drops the focus */
    cui__select_refocus(ui, id, sid, p && p->open && o->searchable, disabled);
    if (building) {
        if (o->searchable) {
            cui_input_opts io;
            memset(&io, 0, sizeof io);
            io.placeholder = "Search";
            io.size = CUI_SIZE_SM;
            io.autofocus = p->open;
            /* as in the multi-select: a focus change made while the list opened wins */
            if (p->open && p->opened_frame == ui->frame - 1 && ui->focus == id && !ui->focus_next_request) ui->focus = sid;
            int box = cui__node_new(ui, 0);
            ui->nodes[box].pad[0] = 2; ui->nodes[box].pad[2] = 4;
            cui__open(ui, box);
            cui__text_field(ui, sid, st->query, sizeof st->query, &io, false, 0, CUI_ICON_SEARCH);
            cui__close(ui);
        }
        cui__menu_nav *nav = cui_state(ui, pid ^ 0x4E4156u, sizeof *nav);
        int shown_count = 0;
        cui_box sb;
        memset(&sb, 0, sizeof sb);
        sb.height = CUI_FIT;
        sb.max_height = 300;
        cui_id scid = cui_make_id(ui, "#list");
        ui->pb_stack[ui->pb_depth - 1].reveal_id = scid;
        cui__scroll_begin_ex(ui, scid, &sb, false);
        ui->nodes[cui__current(ui)].h = CUI_FIT;
        ui->nodes[cui__current(ui)].min_h = 0;
        for (int k = 0; k < count; k++) {
            if (o->searchable && !cui__contains_ci(items[k], st->query)) continue;
            cui_menu_item_opts mo;
            memset(&mo, 0, sizeof mo);
            mo.checked = k == *index;
            mo.icon = o->icons ? o->icons[k] : NULL;
            cui_push_id_int(ui, k);
            if (cui_menu_item_ex(ui, items[k], &mo)) *index = k;
            cui_pop_id(ui);
            shown_count++;
        }
        if (shown_count == 0) {
            int e = cui__node_new(ui, 0);
            ui->nodes[e].pad[0] = ui->nodes[e].pad[2] = 10; ui->nodes[e].pad[3] = 10;
            cui__open(ui, e);
            cui__text_node(ui, "No results", -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), CUI_C(ui, TEXT_MUTED), false);
            cui__close(ui);
        }
        (void)nav;
        cui__scroll_end_ex(ui);
        cui__popup_end(ui);
    }
    cui__select_refocus(ui, id, sid, p && p->open && o->searchable, disabled);   /* an item was picked */
    return *index != old;
}

/* ------------------------------------------------------------------------ */
/* Tooltip                                                                  */
/* ------------------------------------------------------------------------ */

typedef struct { char text[256]; cui_id anchor, shown; cui_spring t, ox, oy; double last_shown; bool visible, passive; } cui__tooltip_state;
static cui__tooltip_state *cui__tooltip_get(cui_ctx *ui) { return cui_state(ui, 0x7001717u, sizeof(cui__tooltip_state)); }

/** Copies a tooltip's text, up to 255 bytes, ending before a character that does not fit whole. */
static void cui__tooltip_set_text(cui__tooltip_state *tt, const char *text) {
    const int cap = (int)sizeof tt->text - 1;
    size_t n = strlen(text);
    int len = n > (size_t)cap ? cui__utf8_cut(text, cap + 1, cap) : (int)n;
    memcpy(tt->text, text, (size_t)len);
    tt->text[len] = 0;
}

/** Hover starts cold until a tooltip has actually appeared. */
void cui_tooltip(cui_ctx *ui, const char *text) {
    cui_id anchor = ui->last_id;
    if (!anchor || !text) return;
    cui__tooltip_state *tt = cui__tooltip_get(ui);
    bool hovered = ui->hot == anchor && ui->active == 0 && !ui->mdown[0];
    if (hovered) {
        if (ui->tooltip_id != anchor) {
            ui->tooltip_id = anchor;
            ui->hover_start = ui->time;
        }
        bool warm = tt->last_shown > 0 && ui->time - tt->last_shown < 0.4;
        float delay = warm ? 0.0f : 0.55f;
        if (ui->time - ui->hover_start >= delay) {
            cui__tooltip_set_text(tt, text);
            tt->anchor = anchor;
            tt->visible = true;
            tt->passive = false;
        } else {
            cui__wakeup_after(ui, (float)(delay - (ui->time - ui->hover_start)) + 0.01f);
        }
    } else if (ui->tooltip_id == anchor) {
        ui->tooltip_id = 0;
    }
}

/** Like cui_tooltip, for a rect that is not interactive (a truncated label). A
 * widget's own tooltip wins if both ask in the same frame. */
void cui__tooltip_passive(cui_ctx *ui, cui_id anchor, const char *text) {
    cui__tooltip_state *tt = cui__tooltip_get(ui);
    if (tt->visible && !tt->passive) return;
    if (ui->active != 0) return;
    /* callers test the pointer against a plain rect; a menu, popover or dialog
     * open above that rect owns the pointer, so its label stays quiet */
    if (ui->hot_layer != ui->current_layer) return;
    if (ui->tooltip_id != anchor) { ui->tooltip_id = anchor; ui->hover_start = ui->time; }
    bool warm = tt->last_shown > 0 && ui->time - tt->last_shown < 0.4;
    float delay = warm ? 0.0f : 0.7f;
    if (ui->time - ui->hover_start >= delay) {
        cui__tooltip_set_text(tt, text);
        tt->anchor = anchor;
        tt->visible = true;
        tt->passive = true;
    } else {
        cui__wakeup_after(ui, (float)(delay - (ui->time - ui->hover_start)) + 0.01f);
    }
}

void cui_tooltip_rect(cui_ctx *ui, const char *text, cui_rect r) {
    if (!text || r.w <= 0 || r.h <= 0) return;
    if (!(ui->mx >= r.x && ui->mx < r.x + r.w && ui->my >= r.y && ui->my < r.y + r.h)) return;
    cui_id id = cui_make_id(ui, text) ^ 0x7091A7u;   /* an anchor of its own: the rectangle, as a part's would be */
    cui_state_entry *e = cui__state_entry(ui, id);
    e->rect = r;
    e->has_rect = true;
    cui__tooltip_passive(ui, id, text);
}

static void cui__tooltip_render(cui_ctx *ui) {
    cui__tooltip_state *tt = cui__tooltip_get(ui);
    bool show = tt->visible && (tt->passive || ui->hot == tt->anchor);
    cui__spring(ui, &tt->t, show ? 1.0f : 0.0f, show ? 0.2f : 0.12f, 0.0f);
    if (show) tt->last_shown = ui->time;
    tt->visible = false;
    if (!show) tt->passive = false;
    if (tt->t.x <= 0.01f || !tt->anchor) { tt->shown = 0; tt->ox.x = tt->oy.x = 0; return; }
    /* moving to a neighbour while warm, the tooltip travels from where it was instead of popping again */
    if (tt->anchor != tt->shown) {
        if (tt->shown && tt->t.x > 0.3f && cui__has_prev_rect(ui, tt->shown) && cui__has_prev_rect(ui, tt->anchor)) {
            cui_rect a = cui__prev_rect(ui, tt->shown), b = cui__prev_rect(ui, tt->anchor);
            tt->ox.x += (a.x + a.w * 0.5f) - (b.x + b.w * 0.5f);
            tt->oy.x += a.y - b.y;
        }
        tt->shown = tt->anchor;
    }
    cui__spring(ui, &tt->ox, 0, 0.32f, 0.08f);
    cui__spring(ui, &tt->oy, 0, 0.32f, 0.08f);
    float t = cui__clampf(tt->t.x, 0, 1);
    int root = cui__float_begin(ui, 0x7001718u, 0x7FFFFFF0, tt->anchor, CUI_PLACE_TOP, 6);
    cui_node *n = &ui->nodes[root];
    /* the inverse of the theme: the foreground token as the bubble, the background token as its text,
     * so the app's palette (not a fixed neutral per mode) sets the tooltip's colors */
    n->bg = CUI_C(ui, FOREGROUND);
    n->radius = CUI_CORNERS(CUI__R_ITEM(ui));
    n->pad[0] = n->pad[2] = 5; n->pad[1] = n->pad[3] = 9;
    n->opacity = t;
    n->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
    n->tx = tt->ox.x;
    n->ty = (1 - t) * 3 + tt->oy.x;
    n->max_w = 280;
    n->elevation = CUI_ELEVATION_RAISED;
    cui_color fg = CUI_C(ui, BACKGROUND);
    if (ui->theme.over.tooltip) {   /* a small panel like the menus' */
        fg = CUI_C(ui, FOREGROUND);
        n->bg = CUI_C(ui, SURFACE_RAISED);
        n->border = 1;
        n->border_color = cui__float_edge(ui, 0.07f);
        n->elevation = CUI_ELEVATION_FLOATING;
        n->elevation_alpha = 0.7f;
    }
    /* "Label  ·  Ctrl B": the shortcut sits beside the label as quiet key caps */
    const char *sep = strstr(tt->text, "  \xc2\xb7  ");
    if (sep) {
        n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
        /* the caps sit as far from the right edge as from the top and bottom */
        n->pad[1] = 5; n->pad[3] = 8;
        int tx = cui__text_node(ui, tt->text, (int)(sep - tt->text), CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), fg, false);
        ui->nodes[tx].line_height = 1.35f;
        const char *keys = sep + 6;
        int row = cui__node_new(ui, 0);
        ui->nodes[row].dir = CUI_ROW; ui->nodes[row].gap = 3;
        cui__open(ui, row);
        while (*keys) {
            const char *e = strchr(keys, ' ');
            int len = e ? (int)(e - keys) : (int)strlen(keys);
            if (len > 0) {
                int k = cui__node_new(ui, 0);
                cui_node *kn = &ui->nodes[k];
                kn->pad[1] = kn->pad[3] = 5; kn->pad[0] = kn->pad[2] = 1;
                kn->radius = CUI_CORNERS(4);
                kn->bg = cui_alpha(fg, 0.14f);
                kn->min_w = 18;
                kn->dir = CUI_ROW; kn->justify = CUI_JUSTIFY_CENTER;
                cui__open(ui, k);
                int kt = cui__text_node(ui, keys, len, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_xs), cui_alpha(fg, 0.75f), false);
                ui->nodes[kt].line_height = 1.4f;
                cui__close(ui);
            }
            if (!e) break;
            keys = e + 1;
        }
        cui__close(ui);
    } else {
        int tx = cui__text_node(ui, tt->text, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), fg, true);
        ui->nodes[tx].line_height = 1.35f;
    }
    cui__float_end(ui);
}

/* ------------------------------------------------------------------------ */
/* Dialogs and sheets                                                       */
/* ------------------------------------------------------------------------ */

/* A dialog the user may move and resize keeps its offset from the centre and
 * its size here; grab is what the pointer is holding (CUI__GRAB_*) and the
 * rest is where the grab began. opener is the control that had the focus
 * when the modal opened, which gets it back when the modal closes. */
typedef struct {
    cui_spring t; uint64_t opened; bool was_open; int z;
    cui_id opener;
    float dx, dy, w, h;
    int grab;
    float gx, gy, x0, y0, w0, h0;
} cui__modal_state;

enum { CUI__GRIP_DRAG = 1, CUI__GRIP_RESIZE = 2 };

#define CUI__DIALOG_MIN_W 240.0f
#define CUI__DIALOG_MIN_H 120.0f
#define CUI__DIALOG_EDGE_IN 6.0f     /* grab zone inside the border */
#define CUI__DIALOG_EDGE_OUT 3.0f    /* and outside it */

int cui__grab_edges(cui_rect r, float x, float y, float in, float out) {
    if (x < r.x - out || x > r.x + r.w + out || y < r.y - out || y > r.y + r.h + out) return 0;
    /* a box narrower than two zones (a small item, far zoomed out) is in both of an axis' zones:
     * the nearer edge is the one meant */
    bool l = x < r.x + in, rt = x > r.x + r.w - in, t = y < r.y + in, b = y > r.y + r.h - in;
    if (l && rt) { if (x - r.x <= r.x + r.w - x) rt = false; else l = false; }
    if (t && b) { if (y - r.y <= r.y + r.h - y) b = false; else t = false; }
    return (l ? CUI__GRAB_LEFT : 0) | (rt ? CUI__GRAB_RIGHT : 0) | (t ? CUI__GRAB_TOP : 0) | (b ? CUI__GRAB_BOTTOM : 0);
}

/* Which edges of the dialog's panel the point is on (CUI__GRAB_* bits), 0 when it is not near the border. */
static int cui__dialog_edges(cui_rect r, float x, float y) {
    return cui__grab_edges(r, x, y, CUI__DIALOG_EDGE_IN, CUI__DIALOG_EDGE_OUT);
}

/* While a grab is held, turn the pointer's travel into a new offset and size. */
static void cui__dialog_follow(cui_ctx *ui, cui__modal_state *st) {
    float ddx = ui->mx - st->gx, ddy = ui->my - st->gy;
    if (st->grab & CUI__GRAB_MOVE) { st->dx = st->x0 + ddx; st->dy = st->y0 + ddy; return; }
    /* the panel is centred, so moving one edge by d moves the centre by d / 2 */
    if (st->grab & (CUI__GRAB_LEFT | CUI__GRAB_RIGHT)) {
        float sign = (st->grab & CUI__GRAB_RIGHT) ? 1.0f : -1.0f;
        st->w = cui__clampf(st->w0 + sign * ddx, CUI_MIN(CUI__DIALOG_MIN_W, ui->vw - 32), ui->vw - 32);
        st->dx = st->x0 + sign * (st->w - st->w0) * 0.5f;
    }
    if (st->grab & (CUI__GRAB_TOP | CUI__GRAB_BOTTOM)) {
        float sign = (st->grab & CUI__GRAB_BOTTOM) ? 1.0f : -1.0f;
        st->h = cui__clampf(st->h0 + sign * ddy, CUI__DIALOG_MIN_H, CUI_MAX(CUI__DIALOG_MIN_H, ui->vh - 48));
        st->dy = st->y0 + sign * (st->h - st->h0) * 0.5f;
    }
}

/* Input for a dialog that can be moved or resized, read against last frame's
 * rectangle like every other control. It runs before the scrim reads the
 * pointer: a grab holds ui->active, so letting go outside the panel is not a
 * click on the scrim. */
static void cui__dialog_grip(cui_ctx *ui, cui__modal_state *st, cui_id id, cui_id scrim, int grip) {
    cui_id head = id ^ 0xD2A6u, edge = id ^ 0x6A1Fu;
    cui_rect pr = cui__prev_rect(ui, id ^ 0x9A4Eu);
    bool settled = st->t.x > 0.99f && pr.w > 0;
    int zone = 0;
    if ((grip & CUI__GRIP_RESIZE) && settled && (ui->active == 0 || ui->active == edge)) {
        zone = cui__dialog_edges(pr, ui->mx, ui->my);
        /* a control on the border (the close button) wins */
        if (zone && ui->hot && ui->hot != scrim && ui->hot != head) zone = 0;
    }
    if (zone && ui->mpressed[CUI_MOUSE_LEFT] && ui->active == 0) {
        ui->active = edge;
        st->grab = zone;
        st->gx = ui->mx; st->gy = ui->my; st->x0 = st->dx; st->y0 = st->dy;
        st->w0 = st->w > 0 ? st->w : pr.w;
        st->h0 = st->h > 0 ? st->h : pr.h;
        if (!(st->w > 0)) st->w = st->w0;
        if (!(st->h > 0)) st->h = st->h0;
    }
    if (grip & CUI__GRIP_DRAG) {
        cui_interact hr = cui__interact(ui, head, CUI_IF_DRAG);
        if (hr.hovered || hr.active) cui__set_cursor(ui, CUI_CURSOR_MOVE);
        if (hr.active && hr.pressed && !st->grab) {
            st->grab = CUI__GRAB_MOVE;
            st->gx = ui->mx; st->gy = ui->my; st->x0 = st->dx; st->y0 = st->dy;
        }
    }
    bool held = (ui->active == edge || ui->active == head) && ui->mdown[CUI_MOUSE_LEFT];
    if (!held) {
        st->grab = 0;
        if (ui->active == edge) ui->active = 0;   /* the edge id has no control to clear it */
    }
    if (st->grab) cui__dialog_follow(ui, st);
    if (zone || (st->grab && !(st->grab & CUI__GRAB_MOVE))) {
        int g = st->grab ? st->grab : zone;
        cui__set_cursor(ui, (g & (CUI__GRAB_LEFT | CUI__GRAB_RIGHT)) ? CUI_CURSOR_RESIZE_EW : CUI_CURSOR_RESIZE_NS);
    }
    /* keep the stored width inside the window, even after the window shrinks */
    if (st->w > 0) st->w = cui__clampf(st->w, CUI_MIN(CUI__DIALOG_MIN_W, ui->vw - 32), ui->vw - 32);
    /* keep the panel inside the window */
    float sw = st->w > 0 ? st->w : pr.w, sh = st->h > 0 ? st->h : pr.h;
    float mx = CUI_MAX(0, (ui->vw - sw) * 0.5f), my = CUI_MAX(0, (ui->vh - sh) * 0.5f);
    st->dx = cui__clampf(st->dx, -mx, mx);
    st->dy = cui__clampf(st->dy, -my, my);
}

/* Where `id` is in a focus order (the last frame's or this one's so far), or -1. */
static int cui__focus_index(const cui__focus_entry *order, int count, cui_id id) {
    for (int i = 0; i < count; i++) if (order[i].id == id) return i;
    return -1;
}

/* On the frame a modal closes, give the focus back to the control that had it
 * when the modal opened, as platform dialogs do. The focus stays where it is
 * when the app or the user moved it out of the modal, and when the opener is
 * no longer built. A popover the app closes on the same frame as the modal is
 * still inside it: its button that closed both has the focus. So is a control
 * that is no longer built, last frame or this one: the app removed it while the
 * modal was open (a Save button replaced by a spinner). The focus also
 * stays when another modal is open and the opener is behind it, as when a
 * dialog's button closes it and opens the next one: Enter would press that
 * control through the scrim. That modal is the one built before this one in
 * this frame, or the one on top in the last frame. */
static void cui__modal_return_focus(cui_ctx *ui, cui_id modal, cui_id opener) {
    if (ui->focus) {
        int i = cui__focus_index(ui->prev_focus_order, ui->prev_focus_count, ui->focus);
        if (i < 0 && cui__focus_index(ui->focus_order, ui->focus_count, ui->focus) >= 0) return;   /* new, built before the modal */
        if (i >= 0 && !cui__layer_in_modal(ui, ui->prev_focus_order[i].layer, modal, true)) return;
    }
    int at = opener ? cui__focus_index(ui->prev_focus_order, ui->prev_focus_count, opener) : -1;
    if (at < 0) return;
    cui_id above = ui->modal.id ? ui->modal.id : (ui->prev_modal.id != modal ? ui->prev_modal.id : 0);
    if (above && !cui__layer_in_modal(ui, ui->prev_focus_order[at].layer, above, false)) return;
    /* the opener was most likely built before this, without its ring: draw once more, since
     * with reduced motion no exit animation asks for that frame */
    if (ui->focus != opener) cui_request_redraw(ui);
    ui->focus = opener;
}


static bool cui__modal_begin(cui_ctx *ui, cui_id id, const char *title, bool *open, const char *description, float width,
                             bool persistent, bool close_button, int kind, cui_side side, int grip, const cui_modal_opts *bare) {
    cui__modal_state *st = cui_state(ui, id, sizeof *st);
    bool is_open = open && *open;
    if (is_open && !st->was_open) {
        st->opened = ui->frame; st->z = 1000 + ++ui->layer_seq;
        st->dx = st->dy = st->w = st->h = 0; st->grab = 0;   /* a dialog opens centred at its own size */
        st->opener = ui->focus;
    }
    if (!is_open && st->was_open) cui__modal_return_focus(ui, id, st->opener);
    st->was_open = is_open;
    float target = is_open ? 1.0f : 0.0f;
    if (is_open) {
        if (kind != 1) cui__spring(ui, &st->t, target, CUI__SPRING_DIALOG);
        else cui__spring(ui, &st->t, target, 0.42f, 0.0f);   /* sheets travel the height of the screen */
    } else cui__spring(ui, &st->t, target, CUI__SPRING_EXIT);
    if (!is_open && st->t.x <= 0.01f) { st->t.x = 0; st->t.v = 0; return false; }
    float t = cui__clampf(st->t.x, 0, 1);
    cui_id scrim_id = id ^ 0x5C819u;
    int z = st->z ? st->z : 1000 + ++ui->layer_seq;
    st->z = z;
    /* Esc and click outside: only the topmost modal reacts, and only when no popup inside it is open */
    bool topmost = ui->prev_modal.id == 0 || ui->prev_modal.id == id;
    for (int i = 0; i < ui->popup_count; i++) if (ui->popups[i].open) topmost = false;
    if (is_open && !persistent && topmost) {
        /* while a text field has focus, the first Esc leaves the field */
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE) && !ui->edit_prev) { *open = false; ui->kpressed[CUI_KEY_ESCAPE] = 0; }
    }
    if (is_open && (!ui->modal.id || z > ui->modal.z)) {
        ui->modal = (cui_modal_layer){ id, z };
        /* move keyboard focus into the dialog when it opens */
        if (st->opened == ui->frame && ui->focus_visible) ui->focus = 0;
    }
    if (is_open && kind == 0 && grip) cui__dialog_grip(ui, st, id, scrim_id, grip);
    cui_interact scrim_r = cui__interact(ui, scrim_id, 0);
    if (is_open && !persistent && topmost && scrim_r.clicked && !scrim_r.keyboard_activate) *open = false;
    int root = cui__float_begin(ui, id, z, 0, CUI__PLACE_FULL, 0);
    cui_node *rn = &ui->nodes[root];
    rn->id = scrim_id;
    ui->current_layer = id;
    rn->bg = cui_alpha(kind == 2 && bare->scrim.a > 0 ? bare->scrim : CUI_C(ui, SCRIM), t);
    rn->flags |= CUI_NF_BLOCKER | CUI_NF_INTERACTIVE;
    rn->dir = CUI_STACK;
    if (kind != 1) { rn->align = CUI_ALIGN_CENTER; rn->justify = CUI_JUSTIFY_CENTER; }
    else {
        rn->pad[0] = rn->pad[1] = rn->pad[2] = rn->pad[3] = 8;
        rn->align = side == CUI_SIDE_LEFT ? CUI_ALIGN_START : CUI_ALIGN_END;
        rn->justify = side == CUI_SIDE_TOP ? CUI_JUSTIFY_START : (side == CUI_SIDE_BOTTOM ? CUI_JUSTIFY_END : CUI_JUSTIFY_START);
        if (side == CUI_SIDE_TOP || side == CUI_SIDE_BOTTOM) rn->align = CUI_ALIGN_START;
    }
    int panel = cui__node_new(ui, id ^ 0x9A4Eu);
    cui_node *pn = &ui->nodes[panel];
    pn->bg = CUI_C(ui, SURFACE_RAISED);
    pn->border = 1;
    pn->border_color = cui__float_edge(ui, 0.06f);
    pn->radius = CUI_CORNERS(ui->theme.radius_surface);
    pn->elevation = CUI_ELEVATION_DIALOG;
    pn->elevation_alpha = 1;
    pn->pad[0] = pn->pad[1] = pn->pad[2] = pn->pad[3] = 24;
    pn->gap = 16;
    pn->flags |= CUI_NF_HIT_OPAQUE;
    if (kind == 2) {   /* bare: the app's own card; `width` and the bare look come from cui__bare */
        float m = bare->margin > 0 ? bare->margin : 32;
        float bw = bare->width > 0 ? bare->width : 720, bh = bare->height > 0 ? bare->height : 520;
        pn->w = CUI_PX(CUI_MAX(0, CUI_MIN(bw, ui->vw - 2 * m)));
        if (bare->height < 0) { pn->h = CUI_FIT; pn->max_h = CUI_MAX(0, ui->vh - 2 * m); }
        else pn->h = CUI_PX(CUI_MAX(0, CUI_MIN(bh, ui->vh - 2 * m)));
        pn->pad[0] = pn->pad[1] = pn->pad[2] = pn->pad[3] = 0;
        pn->gap = 0;
        pn->flags |= CUI_NF_CLIP;
        if (bare->radius > 0) pn->radius = CUI_CORNERS(bare->radius);
        if (bare->bg.a > 0) pn->bg = bare->bg;
        if (bare->border_color.a > 0) pn->border_color = bare->border_color;
        pn->opacity = t;
        pn->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
        pn->ty = (1 - t) * 10;
    } else if (kind == 0) {
        pn->w = CUI_PX(st->w > 0 ? st->w : CUI_MIN(width, ui->vw - 32));
        pn->max_h = ui->vh - 48;
        if (st->h > 0) { pn->h = CUI_PX(st->h); pn->flags |= CUI_NF_CLIP; }
        pn->opacity = t;
        pn->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
        /* a moved dialog is laid out where it is drawn, so what is in it reads
           the pointer against its own rectangle */
        pn->move_x = st->dx; pn->move_y = st->dy;
        pn->ty = (1 - t) * 10;
    } else {
        bool horiz = side == CUI_SIDE_LEFT || side == CUI_SIDE_RIGHT;
        if (horiz) { pn->w = CUI_PX(CUI_MIN(width, ui->vw - 16)); pn->h = CUI_PX(ui->vh - 16); }
        else { pn->w = CUI_PX(ui->vw - 16); pn->h = CUI_PX(CUI_MIN(width, ui->vh - 16)); }
        float dist = (horiz ? width : width) + 24;
        float off = (1 - t) * dist;
        if (side == CUI_SIDE_RIGHT) pn->tx = off;
        else if (side == CUI_SIDE_LEFT) pn->tx = -off;
        else if (side == CUI_SIDE_BOTTOM) pn->ty = off;
        else pn->ty = -off;
    }
    cui__open(ui, panel);
    cui__modal_build *b = &ui->mb_stack[ui->mb_depth < 8 ? ui->mb_depth : 7];
    if (ui->mb_depth < 8) ui->mb_depth++;
    b->id = id;
    b->disabled_pushed = !is_open;
    if (!is_open) cui_push_disabled(ui, true);
    if (ui->dialog_depth < 8) ui->dialog_stack[ui->dialog_depth++] = id;
    cui_push_id_int(ui, (int)id);
    if (kind == 2) return true;   /* bare: no header */
    /* header */
    int head = cui__node_new(ui, (kind == 0 && (grip & CUI__GRIP_DRAG)) ? id ^ 0xD2A6u : 0);
    if (kind == 0 && (grip & CUI__GRIP_DRAG)) cui__mark_interactive(ui, head, 0);
    ui->nodes[head].dir = CUI_ROW; ui->nodes[head].align = CUI_ALIGN_START; ui->nodes[head].gap = 12;
    cui__open(ui, head);
    int hc = cui__node_new(ui, 0);
    ui->nodes[hc].gap = 6; ui->nodes[hc].w = CUI_FILL;
    cui__open(ui, hc);
    int tt = cui__text_node(ui, title, cui__display_len(title), CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.heading[3]), CUI_C(ui, FOREGROUND), true);
    ui->nodes[tt].line_height = 1.3f;
    if (description) {
        int dt = cui__text_node(ui, description, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), CUI_C(ui, TEXT_SECONDARY), true);
        ui->nodes[dt].line_height = 1.5f;
    }
    cui__close(ui);
    if (close_button) {
        cui_button_opts bo;
        memset(&bo, 0, sizeof bo);
        bo.size = CUI_SIZE_SM;
        bo.tooltip = "Close";
        if (cui_icon_button_ex(ui, CUI_ICON_X, &bo) && open) *open = false;
        ui->nodes[ui->last_node].ty = -4;
        ui->nodes[ui->last_node].tx = 6;
    }
    cui__close(ui);
    if (kind == 1) {
        /* sheet content scrolls */
        cui_box sb;
        memset(&sb, 0, sizeof sb);
        sb.height = CUI_FILL;
        sb.gap = 16;
        cui__scroll_begin_ex(ui, cui_make_id(ui, "#sheet-body"), &sb, false);
    }
    return true;
}

static void cui__modal_end(cui_ctx *ui, int kind) {
    if (kind == 1) cui__scroll_end_ex(ui);
    cui_pop_id(ui);
    cui__close(ui);           /* panel */
    cui__float_end(ui);       /* root */
    if (ui->dialog_depth > 0) ui->dialog_depth--;
    if (ui->mb_depth > 0) {
        cui__modal_build *b = &ui->mb_stack[--ui->mb_depth];
        if (b->disabled_pushed) cui_pop_disabled(ui);
    }
}

bool cui_dialog_begin(cui_ctx *ui, const char *title, bool *open, const cui_dialog_opts *o) {
    cui_dialog_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, title) ^ 0xD1A106u;
    return cui__modal_begin(ui, id, title, open, o->description, o->width > 0 ? o->width : 440, o->persistent, !o->no_close_button, 0, CUI_SIDE_RIGHT,
                             (o->draggable ? CUI__GRIP_DRAG : 0) | (o->resizable ? CUI__GRIP_RESIZE : 0), NULL);
}

void cui_dialog_end(cui_ctx *ui) { cui__modal_end(ui, 0); }

void cui_dialog_footer_begin(cui_ctx *ui) {
    /* a dialog resized taller than its content keeps the footer at the bottom edge */
    if (ui->dialog_depth > 0) {
        cui__modal_state *st = cui_state(ui, ui->dialog_stack[ui->dialog_depth - 1], sizeof *st);
        if (st->h > 0) {
            int fill = cui__node_new(ui, 0);
            ui->nodes[fill].h = CUI_FILL;
        }
    }
    int row = cui__node_new(ui, 0);
    cui_node *n = &ui->nodes[row];
    n->dir = CUI_ROW; n->gap = 8; n->justify = CUI_JUSTIFY_END;
    n->pad[0] = 8;
    cui__open(ui, row);
}

void cui_dialog_footer_end(cui_ctx *ui) { cui__close(ui); }

bool cui_sheet_begin(cui_ctx *ui, const char *title, bool *open, const cui_sheet_opts *o) {
    cui_sheet_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, title) ^ 0x5EE7u;
    return cui__modal_begin(ui, id, title, open, o->description, o->size > 0 ? o->size : 400, false, true, 1, o->side, 0, NULL);
}

void cui_sheet_end(cui_ctx *ui) { cui__modal_end(ui, 1); }

bool cui_modal_begin(cui_ctx *ui, const char *id_text, bool *open, const cui_modal_opts *o) {
    cui_modal_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_text) ^ 0xBA4Eu;
    return cui__modal_begin(ui, id, id_text, open, NULL, 0, o->persistent, false, 2, CUI_SIDE_RIGHT, 0, o);
}

void cui_modal_end(cui_ctx *ui) { cui__modal_end(ui, 2); }

/* ------------------------------------------------------------------------ */
/* Toasts                                                                   */
/* ------------------------------------------------------------------------ */

/** Start the timer at creation so an idle interval cannot age a new toast. */
int cui_toast_ex(cui_ctx *ui, const char *title, const cui_toast_opts *o) {
    cui_toast_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    if (ui->toast_count >= CUI_MAX_TOASTS) {
        memmove(&ui->toasts[0], &ui->toasts[1], sizeof(cui_toast_item) * (CUI_MAX_TOASTS - 1));
        ui->toast_count--;
    }
    cui_toast_item *t = &ui->toasts[ui->toast_count++];
    memset(t, 0, sizeof *t);
    t->handle = ui->toast_next_handle++;
    t->last_tick = ui->time;
    snprintf(t->title, sizeof t->title, "%s", title ? title : "");
    if (o->description) snprintf(t->desc, sizeof t->desc, "%s", o->description);
    if (o->action) snprintf(t->action, sizeof t->action, "%s", o->action);
    t->tone = o->tone;
    t->show_timer = o->show_timer;
    t->duration = o->duration != 0 ? o->duration : (o->show_timer ? 6.0f : 4.0f);
    t->height = 64;
    ui->animating = true;
    return t->handle;
}

bool cui_toast_action_clicked(cui_ctx *ui, int handle) {
    for (int i = 0; i < ui->toast_count; i++)
        if (ui->toasts[i].handle == handle && ui->toasts[i].action_clicked) { ui->toasts[i].action_clicked = false; return true; }
    return false;
}

void cui_toast_dismiss(cui_ctx *ui, int handle) {
    for (int i = 0; i < ui->toast_count; i++) if (ui->toasts[i].handle == handle) ui->toasts[i].dismissed = true;
}

typedef struct { float hover; bool paused; } cui__toasts_state;

typedef struct { float frac; cui_color c; } cui__toast_timer;
static void cui__paint_toast_timer(cui_ctx *ui, cui_node *n, void *data) {
    cui__toast_timer *p = data;
    cui_rect r = n->rect;
    float inset = n->radius.bl;
    float w = (r.w - inset * 2) * cui__clampf(p->frac, 0, 1);
    if (w > 0) cui_draw_rect(ui, (cui_rect){ r.x + inset, r.y + r.h - 3, w, 2 }, CUI_CORNERS(1), p->c);
}

/** Account for elapsed time before handling input, pausing while hovered. */
static void cui__toasts_render(cui_ctx *ui) {
    if (ui->toast_count == 0) return;
    cui_id root_id = 0x70A57u;
    cui__toasts_state *ts = cui_state(ui, root_id, sizeof *ts);
    bool hovered = ui->hot_layer == root_id;
    /* The elapsed interval belongs to the previous frame's hover state. */
    bool was_paused = ts->paused;
    ts->paused = hovered;
    cui__tween(ui, &ts->hover, hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    float W = CUI_MIN(360.0f, ui->vw - 32);
    /* age, dismissal, removal */
    for (int i = 0; i < ui->toast_count; i++) {
        cui_toast_item *t = &ui->toasts[i];
        if (t->duration > 0 && !t->dismissed) {
            if (!was_paused) t->age += (float)(ui->time - t->last_tick);
            t->last_tick = ui->time;
            if (t->age >= t->duration) t->dismissed = true;
            else if (!hovered) cui__wakeup_after(ui, t->duration - t->age + 0.01f);
        }
        cui__spring(ui, &t->enter, t->dismissed ? 0.0f : 1.0f, t->dismissed ? 0.22f : 0.38f, 0.0f);
    }
    for (int i = 0; i < ui->toast_count;) {
        cui_toast_item *rt = &ui->toasts[i];
        bool gone = rt->sx.x > 0.5f ? rt->sx.x >= W + 40 : rt->enter.x <= 0.01f;
        if (rt->dismissed && gone) {
            memmove(&ui->toasts[i], &ui->toasts[i + 1], sizeof(cui_toast_item) * (size_t)(ui->toast_count - i - 1));
            ui->toast_count--;
        } else i++;
    }
    if (ui->toast_count == 0) return;
    /* layout: newest at the bottom front; older ones peek behind when collapsed */
    float gap = 8, peek = 10;
    bool expanded = ts->hover > 0.5f;
    float total = 0;
    int visible = 0;
    for (int i = ui->toast_count - 1; i >= 0; i--) {
        cui_toast_item *t = &ui->toasts[i];
        if (t->dismissed) continue;
        total += t->height + (visible ? gap : 0);
        visible++;
    }
    float front_h = ui->toasts[ui->toast_count - 1].height;
    float collapsed_h = front_h + peek * (float)CUI_MIN(visible - 1, 2);
    float H = expanded ? total : collapsed_h;
    if (H < 1) H = front_h;
    /* a stack taller than the window keeps its bottom edge: the oldest toasts go out at the top */
    H = CUI_MIN(H, CUI_MAX(front_h, ui->vh - 16 - 8));
    int root = cui__float_begin(ui, root_id, 0x7FFFFF00, 0, CUI__PLACE_POINT, 0);
    cui_node *rn = &ui->nodes[root];
    rn->fx = ui->vw - W - 16;
    rn->fy = ui->vh - 16 - H;
    rn->w = CUI_PX(W);
    rn->h = CUI_PX(H);
    rn->flags |= CUI_NF_HIT_OPAQUE;
    /* pass 1: positions, newest first. They count from the bottom edge, which stays in place: H
     * changes at once when the stack opens, closes, gains or loses a toast, and only the springs
     * may move the toasts then */
    float ty[CUI_MAX_TOASTS], tsc[CUI_MAX_TOASTS], talpha[CUI_MAX_TOASTS];
    int tlevel[CUI_MAX_TOASTS];
    {
        float y_expanded = 0;
        int depth = 0;
        for (int i = ui->toast_count - 1; i >= 0; i--) {
            cui_toast_item *t = &ui->toasts[i];
            int level = depth;
            float target_y_exp = y_expanded - t->height;
            float target_y_col = -t->height - peek * (float)CUI_MIN(level, 3);
            float target = cui__lerp(target_y_col, target_y_exp, ts->hover);
            if (t->y.x == 0 && t->y.v == 0) t->y.x = target;
            cui__spring(ui, &t->y, target, CUI_SPRING_SMOOTH);
            ty[i] = H + t->y.x;
            tsc[i] = cui__lerp(1.0f - 0.05f * (float)CUI_MIN(level, 3), 1.0f, ts->hover);
            talpha[i] = level >= 3 && !expanded ? 0.0f : 1.0f;
            tlevel[i] = level;
            if (!t->dismissed) { y_expanded -= t->height + gap; depth++; }
        }
    }
    /* pass 2: build oldest first so the newest paints on top */
    for (int i = 0; i < ui->toast_count; i++) {
        cui_toast_item *t = &ui->toasts[i];
        float sc = tsc[i], alpha = talpha[i];
        float e = cui__clampf(t->enter.x, 0, 1);
        cui_id tid = cui__hash(&t->handle, sizeof t->handle, root_id);
        /* swipe right to dismiss: the toast follows the pointer, resists to the left like rubber,
           and a fling or a long drag carries its speed out of the screen */
        if (!t->dismissed) {
            cui_interact sr = cui__interact(ui, tid, CUI_IF_DRAG);
            if (sr.pressed && !t->swiping && ui->mpressed[0]) { t->swiping = true; t->grab_x = ui->mx - t->sx.x; t->vel = 0; }
            if (t->swiping) {
                if (ui->mdown[0]) {
                    float raw = ui->mx - t->grab_x;
                    float dx = raw >= 0 ? raw : raw * W * 0.55f / (W + 0.55f * -raw) * 0.35f;
                    if (ui->dt > 0) t->vel = cui__lerp(t->vel, (dx - t->sx.x) / ui->dt, 0.5f);
                    t->sx.x = dx; t->sx.v = 0;
                    if (fabsf(raw) > 3) cui__set_cursor(ui, CUI_CURSOR_MOVE);
                    ui->animating = true;
                } else {
                    t->swiping = false;
                    if (t->sx.x > W * 0.35f || t->vel > 600) { t->dismissed = true; t->sx.v = CUI_MIN(CUI_MAX(t->vel, 900.0f), 2400.0f); }
                    else t->sx.v = CUI_CLAMP(t->vel, -1500.0f, 1500.0f);
                }
            }
        }
        if (!t->swiping) {
            bool flung = t->dismissed && t->sx.x > 0.5f;
            cui__spring(ui, &t->sx, flung ? W + 48 : 0.0f, flung ? 0.3f : 0.42f, flung ? 0.0f : 0.2f);
        }
        float swipe_fade = 1.0f - 0.7f * cui__clampf(t->sx.x / W, 0, 1);
        int tn = cui__absolute(ui, tid, t->sx.x, ty[i] + (t->sx.x > 0.5f ? 0 : (1 - e) * 24), W, t->height);
        cui__mark_interactive(ui, tn, 0);
        cui_node *n = &ui->nodes[tn];
        n->h = CUI_FIT;
        n->dir = CUI_ROW; n->gap = 12; n->align = CUI_ALIGN_CENTER;
        n->pad[0] = n->pad[2] = 14; n->pad[1] = 12; n->pad[3] = 16;
        n->bg = CUI_C(ui, SURFACE_RAISED);
        n->border = 1;
        n->border_color = cui__float_edge(ui, 0.07f);
        n->radius = CUI_CORNERS(ui->theme.radius_control);
        n->elevation = CUI_ELEVATION_FLOATING;
        n->elevation_alpha = 0.8f;
        n->opacity = (t->sx.x > 0.5f && t->dismissed ? 1.0f : e) * alpha * swipe_fade;
        n->scale = sc;
        if (t->show_timer && t->duration > 0) {
            /* a draining line: how long the action stays available */
            cui__toast_timer *tp = cui__frame_alloc(ui, sizeof *tp);
            tp->frac = 1.0f - t->age / t->duration;
            tp->c = ui->accent == CUI_ACCENT_NEUTRAL ? CUI_C(ui, TEXT_MUTED) : CUI_C(ui, ACCENT);
            n->paint = cui__paint_toast_timer;
            n->paint_data = tp;
            n->flags |= CUI_NF_PAINT_AFTER;
            if (!hovered && !t->dismissed) ui->animating = true;
        }
        cui_push_id_int(ui, t->handle);
        cui__open(ui, tn);
        const char *icon = NULL;
        cui_color ic = CUI_C(ui, TEXT_SECONDARY);
        switch (t->tone) {
        case CUI_TONE_SUCCESS: icon = CUI_ICON_CIRCLE_CHECK; ic = CUI_C(ui, SUCCESS); break;
        case CUI_TONE_WARNING: icon = CUI_ICON_TRIANGLE_ALERT; ic = CUI_C(ui, WARNING); break;
        case CUI_TONE_DANGER: icon = CUI_ICON_CIRCLE_ALERT; ic = CUI_C(ui, DANGER); break;
        case CUI_TONE_INFO: icon = CUI_ICON_INFO; ic = ui->theme.tone_sky; break;
        default: break;
        }
        /* the buttons are in the middle of the toast, the icon in the middle of the title's first line */
        float title_size = cui__fs(ui, ui->theme.text_body), title_lh = 1.4f;
        int msg = cui__node_new(ui, 0);
        ui->nodes[msg].dir = CUI_ROW; ui->nodes[msg].gap = 12; ui->nodes[msg].align = CUI_ALIGN_START; ui->nodes[msg].w = CUI_FILL;
        cui__open(ui, msg);
        if (icon) {
            int ib = cui__node_new(ui, 0);
            ui->nodes[ib].dir = CUI_ROW; ui->nodes[ib].align = CUI_ALIGN_CENTER; ui->nodes[ib].h = CUI_PX(title_size * title_lh);
            cui__open(ui, ib);
            cui__icon_node(ui, icon, 16, ic);
            cui__close(ui);
        }
        int col = cui__node_new(ui, 0);
        ui->nodes[col].gap = 2; ui->nodes[col].w = CUI_FILL;
        cui__open(ui, col);
        int tt = cui__text_node(ui, t->title, -1, CUI_FONT_MEDIUM, title_size, CUI_C(ui, FOREGROUND), true);
        ui->nodes[tt].line_height = title_lh;
        if (t->desc[0]) cui__text_node(ui, t->desc, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body - 0.5f), CUI_C(ui, TEXT_SECONDARY), true);
        cui__close(ui);
        cui__close(ui);
        if (t->action[0]) {
            cui_button_opts bo;
            memset(&bo, 0, sizeof bo);
            bo.size = CUI_SIZE_SM;
            bo.disabled = t->dismissed;
            if (cui_button_ex(ui, t->action, &bo)) { t->action_clicked = true; t->dismissed = true; }
        }
        cui_button_opts xo;
        memset(&xo, 0, sizeof xo);
        xo.size = CUI_SIZE_SM;
        xo.color = CUI_COLOR_TEXT_MUTED;
        xo.disabled = t->dismissed;
        if (cui_icon_button_ex(ui, CUI_ICON_X, &xo)) t->dismissed = true;
        ui->nodes[ui->last_node].w = CUI_PX(24); ui->nodes[ui->last_node].h = CUI_PX(24);
        ui->nodes[ui->last_node].opacity = 0.35f + 0.65f * ts->hover;
        cui__close(ui);
        cui_pop_id(ui);
        if (tlevel[i] > 0) {
            /* cards stacked behind show only their edge */
            for (int c = ui->nodes[tn].first; c >= 0; c = ui->nodes[c].next) ui->nodes[c].opacity = CUI_MAX(0.001f, ts->hover);
        }
        /* remember the measured height for next frame */
        cui_rect pr = cui__prev_rect(ui, tid);
        if (pr.h > 0) t->height = pr.h;
    }
    cui__float_end(ui);
}

/* ------------------------------------------------------------------------ */
/* Calendar and date picker                                                 */
/* ------------------------------------------------------------------------ */

#include <time.h>

cui_date cui_date_today(void) {
    time_t now = time(NULL);
    struct tm tmv;
#if defined(_WIN32)
    localtime_s(&tmv, &now);
#else
    localtime_r(&now, &tmv);
#endif
    cui_date d = { tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday };
    return d;
}

static int cui__days_in_month(int y, int m) {
    static const int dm[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[(m - 1) % 12];
}

/* 0 = Monday */
static int cui__weekday(int y, int m, int d) {
    static const int t[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (m < 3) y -= 1;
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;  /* 0 = Sunday */
    return (w + 6) % 7;
}

/* What the calendar shows: days, then a click on the title for the months of
 * the year, then a click on the year for twelve years at a time. */
enum { CUI__CAL_DAYS, CUI__CAL_MONTHS, CUI__CAL_YEARS };
typedef struct { int view_y, view_m; bool init; int mode, year0; uint64_t built; } cui__cal_state;   /* built: the last frame it was shown */

/* What the calendar's build phases share. */
typedef struct {
    cui_id id;
    cui__cal_state *st;
    cui_date *value;
    cui_date today;
    float cs;                  /* day cell size */
    bool changed;
} cui__calendar_build;

/** The title, a button that changes the view, with a chevron after it. */
static bool cui__calendar_title(cui_ctx *ui, cui__calendar_build *b, const char *text, const char *icon, const char *tip) {
    cui_id tid = cui__hash_str("#title", b->id);
    cui_interact r = cui__interact(ui, tid, CUI_IF_FOCUSABLE);
    float hv = cui__hover_fade(ui, tid, r.hovered, CUI__T_HOVER);
    float h = cui__control_height(ui, CUI_SIZE_SM);
    int n = cui__node_new(ui, tid);
    cui_node *tn = &ui->nodes[n];
    tn->dir = CUI_ROW; tn->align = CUI_ALIGN_CENTER; tn->gap = 4;
    tn->h = CUI_PX(h);
    tn->pad[1] = 4; tn->pad[3] = 6;
    tn->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    tn->bg = cui_alpha(CUI_C(ui, HOVER), hv * 1.4f);
    cui__mark_interactive(ui, n, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, n);
    int ht = cui__text_node(ui, text, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_body + 1), CUI_C(ui, FOREGROUND), false);
    ui->nodes[ht].line_height = 1.3f;
    ui->nodes[ht].flags |= CUI_NF_TABULAR;
    cui__icon_node(ui, icon, 14, CUI_C(ui, TEXT_MUTED));
    cui__close(ui);
    if (r.focus_visible) {
        float *fa = cui__frame_alloc(ui, sizeof(float));
        *fa = 1;
        ui->nodes[n].paint_data = fa;
        ui->nodes[n].paint = cui__paint_focus_ring_node;
        ui->nodes[n].flags |= CUI_NF_PAINT_AFTER;
    }
    ui->last_id = tid;
    cui_tooltip(ui, tip);
    return r.clicked;
}

/** The title and the buttons that turn the page: a month, a year or twelve years. */
static void cui__calendar_head(cui_ctx *ui, cui__calendar_build *b) {
    cui__cal_state *st = b->st;
    int head = cui__node_new(ui, 0);
    ui->nodes[head].dir = CUI_ROW; ui->nodes[head].gap = 2; ui->nodes[head].align = CUI_ALIGN_CENTER;
    cui__open(ui, head);
    const char *text, *icon = CUI_ICON_CHEVRON_DOWN, *tip, *prev, *next;
    if (st->mode == CUI__CAL_YEARS) {
        text = cui__frame_printf(ui, "%d \xe2\x80\x93 %d", st->year0, st->year0 + 11);
        icon = CUI_ICON_CHEVRON_UP; tip = CUI__WORD(ui, back_to_days, "Back to the days");
        prev = CUI__WORD(ui, prev_years, "Earlier years"); next = CUI__WORD(ui, next_years, "Later years");
    } else if (st->mode == CUI__CAL_MONTHS) {
        text = cui__frame_printf(ui, "%d", st->view_y);
        tip = CUI__WORD(ui, choose_year, "Choose a year");
        prev = CUI__WORD(ui, prev_year, "Previous year"); next = CUI__WORD(ui, next_year, "Next year");
    } else {
        text = cui__month_title(ui, st->view_m - 1, st->view_y);
        tip = CUI__WORD(ui, choose_month, "Choose a month and year"); prev = cui__prev_month_text(ui); next = cui__next_month_text(ui);
    }
    if (cui__calendar_title(ui, b, text, icon, tip)) {
        if (st->mode == CUI__CAL_DAYS) st->mode = CUI__CAL_MONTHS;
        else if (st->mode == CUI__CAL_MONTHS) { st->mode = CUI__CAL_YEARS; st->year0 = st->view_y - ((st->view_y % 12) + 12) % 12; }
        else st->mode = CUI__CAL_DAYS;
    }
    int fill = cui__node_new(ui, 0);
    ui->nodes[fill].w = CUI_FILL;
    cui_button_opts bo;
    memset(&bo, 0, sizeof bo);
    bo.size = CUI_SIZE_SM;
    int turn = 0;   /* the arrows keep their ids in every view, so the focus stays on them */
    bo.tooltip = prev;
    if (cui__icon_button_id(ui, cui__hash_str("#prev", b->id), CUI_ICON_CHEVRON_LEFT, &bo)) turn = -1;
    bo.tooltip = next;
    if (cui__icon_button_id(ui, cui__hash_str("#next", b->id), CUI_ICON_CHEVRON_RIGHT, &bo)) turn = 1;
    if (turn && st->mode == CUI__CAL_YEARS) st->year0 += turn * 12;
    else if (turn && st->mode == CUI__CAL_MONTHS) st->view_y += turn;
    else if (turn) {
        st->view_m += turn;
        if (st->view_m < 1) { st->view_m = 12; st->view_y--; }
        if (st->view_m > 12) { st->view_m = 1; st->view_y++; }
    }
    cui__close(ui);
}

/** Twelve months or twelve years in four rows, as tall as the days so the calendar keeps its size. */
static void cui__calendar_picks(cui_ctx *ui, cui__calendar_build *b) {
    cui__cal_state *st = b->st;
    bool years = st->mode == CUI__CAL_YEARS;
    float days_h = cui__fs(ui, ui->theme.text_sm) * 2.0f + 6 * b->cs + 6 * 2;
    float gap = 4, slot_h = (days_h - 3 * gap) / 4, pill_h = CUI_MIN(36, slot_h);
    cui_box gb;
    memset(&gb, 0, sizeof gb);
    gb.dir = CUI_GRID; gb.columns = 3; gb.gap = gap;
    int grid = cui__node_new(ui, 0);
    cui__apply_box(ui, &ui->nodes[grid], &gb);
    cui__open(ui, grid);
    for (int k = 0; k < 12; k++) {
        int y = years ? st->year0 + k : st->view_y, m = years ? 0 : k + 1;
        int key = years ? -y : y * 100 + m;   /* apart from the days' keys */
        cui_id pid = cui__hash(&key, sizeof key, b->id ^ 0x9E3779B9u);
        cui_interact r = cui__interact(ui, pid, CUI_IF_FOCUSABLE);
        float hv = cui__hover_fade(ui, pid, r.hovered, CUI__T_HOVER);
        bool sel = b->value && b->value->year == y && (years || b->value->month == m);
        bool now = b->today.year == y && (years || b->today.month == m);
        int slot = cui__node_new(ui, 0);
        ui->nodes[slot].h = CUI_PX(slot_h);
        ui->nodes[slot].justify = CUI_JUSTIFY_CENTER;
        cui__open(ui, slot);
        int c = cui__node_new(ui, pid);
        cui_node *cn = &ui->nodes[c];
        cn->h = CUI_PX(pill_h);
        cn->dir = CUI_ROW; cn->align = CUI_ALIGN_CENTER; cn->justify = CUI_JUSTIFY_CENTER;
        cn->radius = CUI_CORNERS(pill_h / 2);
        cn->bg = sel ? CUI_C(ui, CONTROL_ON) : cui_alpha(CUI_C(ui, HOVER), hv * 1.4f);
        if (now && !sel) { cn->border = 1; cn->border_color = CUI_C(ui, BORDER_STRONG); }
        cui__mark_interactive(ui, c, CUI_IF_FOCUSABLE);
        if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
        cui__open(ui, c);
        const char *label = years ? cui__frame_printf(ui, "%d", y) : cui__month_short(ui, k);
        int t = cui__text_node(ui, label, -1, (sel || now) ? CUI_FONT_MEDIUM : CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body),
                               sel ? CUI_C(ui, CONTROL_GLYPH) : CUI_C(ui, FOREGROUND), false);
        ui->nodes[t].line_height = 1.0f;
        ui->nodes[t].flags |= CUI_NF_TABULAR;
        cui__close(ui);
        if (r.focus_visible) {
            float *fa = cui__frame_alloc(ui, sizeof(float));
            *fa = 1;
            ui->nodes[c].paint_data = fa;
            ui->nodes[c].paint = cui__paint_focus_ring_node;
            ui->nodes[c].flags |= CUI_NF_PAINT_AFTER;
        }
        cui__close(ui);
        if (r.clicked) {
            if (years) { st->view_y = y; st->mode = CUI__CAL_MONTHS; }
            else { st->view_m = m; st->mode = CUI__CAL_DAYS; }
            if (r.keyboard_activate) ui->focus = cui__hash_str("#title", b->id);   /* the keys go on from the title */
        }
    }
    cui__close(ui);
}

/** The weekday names and six weeks of days. */
static void cui__calendar_days(cui_ctx *ui, cui__calendar_build *b) {
    cui__cal_state *st = b->st;
    cui_date *value = b->value, today = b->today;
    float cs = b->cs;
    cui_box gb;
    memset(&gb, 0, sizeof gb);
    gb.dir = CUI_GRID; gb.columns = 7; gb.gap = 2;
    int grid = cui__node_new(ui, 0);
    cui__apply_box(ui, &ui->nodes[grid], &gb);
    cui__open(ui, grid);
    for (int k = 0; k < 7; k++) {
        int t = cui__text_node(ui, cui__weekday_min(ui, k), -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
        ui->nodes[t].text_align = CUI_TEXT_CENTER;
        ui->nodes[t].line_height = 2.0f;
    }
    int first = cui__weekday(st->view_y, st->view_m, 1);
    int dim = cui__days_in_month(st->view_y, st->view_m);
    int pm = st->view_m == 1 ? 12 : st->view_m - 1, py = st->view_m == 1 ? st->view_y - 1 : st->view_y;
    int pdim = cui__days_in_month(py, pm);
    for (int cell = 0; cell < 42; cell++) {
        int day = cell - first + 1;
        int y = st->view_y, m = st->view_m;
        bool outside = false;
        if (day < 1) { day += pdim; m = pm; y = py; outside = true; }
        else if (day > dim) { day -= dim; m = st->view_m == 12 ? 1 : st->view_m + 1; y = st->view_m == 12 ? st->view_y + 1 : st->view_y; outside = true; }
        int key = y * 10000 + m * 100 + day;
        cui_id did = cui__hash(&key, sizeof key, b->id);
        cui_interact r = cui__interact(ui, did, CUI_IF_FOCUSABLE);
        float hv_v = cui__hover_fade(ui, did, r.hovered, CUI__T_HOVER), *hv = &hv_v;
        bool sel = value && value->year == y && value->month == m && value->day == day;
        bool is_today = today.year == y && today.month == m && today.day == day;
        int c = cui__node_new(ui, did);
        cui_node *cn = &ui->nodes[c];
        cn->h = CUI_PX(cs);
        cn->dir = CUI_ROW; cn->align = CUI_ALIGN_CENTER; cn->justify = CUI_JUSTIFY_CENTER;
        cn->radius = CUI_CORNERS(cs / 2);
        cn->bg = sel ? CUI_C(ui, CONTROL_ON) : cui_alpha(CUI_C(ui, HOVER), *hv * 1.4f);
        if (is_today && !sel) { cn->border = 1; cn->border_color = CUI_C(ui, BORDER_STRONG); }
        cui__mark_interactive(ui, c, CUI_IF_FOCUSABLE);
        if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
        cui__open(ui, c);
        char buf[4];
        snprintf(buf, sizeof buf, "%d", day);
        cui_color fg = sel ? CUI_C(ui, CONTROL_GLYPH) : outside ? CUI_C(ui, TEXT_MUTED) : CUI_C(ui, FOREGROUND);
        int t = cui__text_node(ui, buf, -1, (sel || is_today) ? CUI_FONT_MEDIUM : CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), fg, false);
        ui->nodes[t].line_height = 1.0f;
        ui->nodes[t].flags |= CUI_NF_TABULAR;
        cui__close(ui);
        if (r.focus_visible) {
            float *fa = cui__frame_alloc(ui, sizeof(float));
            *fa = 1;
            ui->nodes[c].paint_data = fa;
            ui->nodes[c].paint = cui__paint_focus_ring_node;
            ui->nodes[c].flags |= CUI_NF_PAINT_AFTER;
        }
        if (r.clicked && value) {
            value->year = y; value->month = m; value->day = day;
            if (outside) { st->view_y = y; st->view_m = m; }
            b->changed = true;
        }
    }
    cui__close(ui);
}

bool cui_calendar(cui_ctx *ui, const char *id_str, cui_date *value) {
    cui_id id = cui_make_id(ui, id_str);
    cui__cal_state *st = cui_state(ui, id, sizeof *st);
    cui__calendar_build b = { id, st, value, cui_date_today(), 34, false };
    if (!st->init) {
        cui_date base = (value && value->year) ? *value : b.today;
        st->view_y = base.year; st->view_m = base.month; st->init = true;
    }
    if (st->built + 1 != ui->frame) st->mode = CUI__CAL_DAYS;   /* hidden last frame: it opens on the days again */
    st->built = ui->frame;
    cui_push_id(ui, id_str);
    /* 34px day cells, down to 28 when the parent is narrow (phones) */
    cui_rect cpr = cui__prev_rect(ui, id);
    float cs = cpr.w > 0 ? floorf((cpr.w - 12) / 7) : 34;
    b.cs = cs > 34 ? 34 : cs < 28 ? 28 : cs;
    int col = cui__node_new(ui, id);
    ui->nodes[col].gap = 8;
    cui__soft_width(&ui->nodes[col], CUI_FIT, 7 * 34 + 6 * 2);
    ui->nodes[col].min_w = 7 * 28 + 6 * 2;
    ui->nodes[col].flags |= CUI_NF_ADAPTIVE;
    cui__open(ui, col);
    cui__calendar_head(ui, &b);
    if (st->mode == CUI__CAL_DAYS) cui__calendar_days(ui, &b);
    else cui__calendar_picks(ui, &b);
    cui__close(ui);
    cui_pop_id(ui);
    return b.changed;
}

/** Draw the date trigger with a focus ring when reached by keyboard. */
bool cui_date_picker_ex(cui_ctx *ui, const char *id_str, cui_date *value, const cui_date_opts *o) {
    cui_date_opts d;
    memset(&d, 0, sizeof d);
    if (!o) o = &d;
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0xDA7Eu;
    cui_popup *p = cui__popup_get(ui, pid, true);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    if (r.clicked && p) { cui__popup_set(ui, pid, !p->open); p->at_mouse = false; }
    float hv_v = cui__hover_fade(ui, id, r.hovered, CUI__T_HOVER), *hv = &hv_v;
    int col = -1;
    if (o->label) {
        col = cui__node_new(ui, 0);
        ui->nodes[col].gap = 6;
        ui->nodes[col].w = o->width.kind ? o->width : CUI_FILL;
        cui__open(ui, col);
        cui__field_label(ui, o->label);
    }
    float h = cui__control_height(ui, CUI_SIZE_MD);
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
    n->h = CUI_PX(h);
    if (col >= 0) n->w = CUI_FILL; else cui__soft_width(n, o->width, 220);
    n->pad[1] = CUI__FIELD_PAD; n->pad[3] = CUI__FIELD_PAD_ICON;
    n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    n->bg = CUI_C(ui, SURFACE);
    n->border = 1;
    bool open = p && p->open;
    n->border_color = cui_mix(cui__control_edge(ui, *hv),
                              cui__edge_on(ui), open ? 1.0f : 0.0f);
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    cui__icon_node(ui, CUI_ICON_CALENDAR, 16, CUI_C(ui, TEXT_MUTED));
    bool has = value && value->year > 0;
    const char *txt = has ? cui__date_mdy(ui, value->month - 1, value->day, value->year)
                          : (o->placeholder ? o->placeholder : "Pick a date");
    int t = cui__text_node(ui, txt, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), has ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_MUTED), false);
    ui->nodes[t].line_height = 1.3f;
    ui->nodes[t].w = CUI_FILL;
    cui__close(ui);
    if (col >= 0) cui__close(ui);
    cui__focus_ring(ui, i, r.focus_visible ? 1.0f : 0.0f);
    ui->last_id = id;
    bool changed = false;
    int place = cui__prev_rtl(ui, id) ? CUI_PLACE_BOTTOM_END : CUI_PLACE_BOTTOM_START;   /* at the start of the field */
    if (cui__popup_begin(ui, pid, id, place, 0, 12, 0, false)) {
        ui->nodes[cui__current(ui)].min_w = 0;   /* as wide as the calendar, not the field: the days keep their size */
        if (cui_calendar(ui, "#cal", value)) { changed = true; cui__popup_set(ui, pid, false); }
        cui__popup_end(ui);
    }
    return changed;
}

/* ------------------------------------------------------------------------ */
/* Color picker                                                             */
/* ------------------------------------------------------------------------ */

typedef struct {
    float h, s, v;
    bool init;
    cui_color last;
    char hex[16];              /* the text in the hex field: the color, or a draft while it has focus */
    bool editing, pending;     /* the field has focus; its draft is not the color yet */
    bool entered;              /* the field got focus and the mouse button is still down */
} cui__color_state;

/** Read RRGGBB, or RGB when shorthand is allowed, after an optional #. Keeps the opacity of c. */
static bool cui__color_read_hex(const char *s, bool shorthand, cui_color *c) {
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '#') s++;
    int d[6], n = 0;
    for (; n < 6; n++, s++) {
        if (*s >= '0' && *s <= '9') d[n] = *s - '0';
        else if (*s >= 'a' && *s <= 'f') d[n] = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') d[n] = *s - 'A' + 10;
        else break;
    }
    while (*s == ' ' || *s == '\t') s++;
    if (*s || !(n == 6 || (n == 3 && shorthand))) return false;
    if (n == 3) *c = cui__rgba(d[0] * 17, d[1] * 17, d[2] * 17, c->a);
    else *c = cui__rgba(d[0] * 16 + d[1], d[2] * 16 + d[3], d[4] * 16 + d[5], c->a);
    return true;
}

static void cui__rgb_to_hsv(cui_color c, float *h, float *s, float *v) {
    float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    float mx = CUI_MAX(r, CUI_MAX(g, b)), mn = CUI_MIN(r, CUI_MIN(g, b)), d = mx - mn;
    *v = mx;
    *s = mx > 0 ? d / mx : 0;
    if (d <= 0) { *h = 0; return; }
    float hh;
    if (mx == r) hh = fmodf((g - b) / d, 6.0f);
    else if (mx == g) hh = (b - r) / d + 2;
    else hh = (r - g) / d + 4;
    hh *= 60;
    if (hh < 0) hh += 360;
    *h = hh;
}

static cui_color cui__hsv(float h, float s, float v) {
    float c = v * s, x = c * (1 - fabsf(fmodf(h / 60.0f, 2) - 1)), m = v - c;
    float r, g, b;
    if (h < 60) { r = c; g = x; b = 0; } else if (h < 120) { r = x; g = c; b = 0; }
    else if (h < 180) { r = 0; g = c; b = x; } else if (h < 240) { r = 0; g = x; b = c; }
    else if (h < 300) { r = x; g = 0; b = c; } else { r = c; g = 0; b = x; }
    return cui__rgba((int)((r + m) * 255 + 0.5f), (int)((g + m) * 255 + 0.5f), (int)((b + m) * 255 + 0.5f), 255);
}

typedef struct { float h, s, v; } cui__sv_paint;

static void cui__paint_sv(cui_ctx *ui, cui_node *n, void *data) {
    cui__sv_paint *p = data;
    cui_rect r = n->rect;
    cui_color hue = cui__hsv(p->h, 1, 1), white = cui__rgba(255, 255, 255, 255);
    cui_cvert v[4] = { { r.x, r.y, white }, { r.x + r.w, r.y, hue }, { r.x + r.w, r.y + r.h, hue }, { r.x, r.y + r.h, white } };
    uint32_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    cui__draw_triangles(ui, v, 4, idx, 6);
    cui_color clear = cui__rgba(0, 0, 0, 0), black = cui__rgba(0, 0, 0, 255);
    cui_cvert v2[4] = { { r.x, r.y, clear }, { r.x + r.w, r.y, clear }, { r.x + r.w, r.y + r.h, black }, { r.x, r.y + r.h, black } };
    cui__draw_triangles(ui, v2, 4, idx, 6);
    cui_draw_rect_border(ui, r, CUI_CORNERS(0), cui__rgba(0, 0, 0, 0), cui__rgba(0, 0, 0, 30), 1);
    cui_vec2 c = { r.x + p->s * r.w, r.y + (1 - p->v) * r.h };
    cui_draw_circle(ui, c, 7, cui__rgba(255, 255, 255, 255));
    cui_draw_circle(ui, c, 5, cui__hsv(p->h, p->s, p->v));
}

static void cui__paint_hue(cui_ctx *ui, cui_node *n, void *data) {
    float h = *(float *)data;
    cui_rect r = n->rect;
    cui_cvert v[14];
    uint32_t idx[36];
    for (int k = 0; k <= 6; k++) {
        cui_color c = cui__hsv(fminf(k * 60.0f, 359.9f), 1, 1);
        v[k * 2].x = r.x + r.w * k / 6.0f; v[k * 2].y = r.y + 2; v[k * 2].c = c;
        v[k * 2 + 1].x = r.x + r.w * k / 6.0f; v[k * 2 + 1].y = r.y + r.h - 2; v[k * 2 + 1].c = c;
    }
    for (int k = 0; k < 6; k++) {
        uint32_t a = (uint32_t)k * 2;
        uint32_t q[6] = { a, a + 2, a + 3, a, a + 3, a + 1 };
        memcpy(idx + k * 6, q, sizeof q);
    }
    cui_push_clip(ui, r);
    cui__draw_triangles(ui, v, 14, idx, 36);
    cui_pop_clip(ui);
    cui_rect th = { r.x + r.w * h / 360.0f - 4, r.y, 8, r.h };
    cui_draw_rect_border(ui, th, CUI_CORNERS(4), cui__hsv(h, 1, 1), cui__rgba(255, 255, 255, 255), 2);
}

/* Opens the popover of the color picker with this id from code (a double
 * click on a gradient stop), in sync with the color it will edit. */
void cui__color_picker_open(cui_ctx *ui, cui_id id, cui_color value) {
    cui__color_state *st = cui_state(ui, id, sizeof *st);
    cui__rgb_to_hsv(value, &st->h, &st->s, &st->v);
    st->init = true;
    st->last = value;
    cui__popup_set(ui, id ^ 0xC010Eu, true);
    cui_popup *p = cui__popup_get(ui, id ^ 0xC010Eu, false);
    if (p) p->at_mouse = false;
}

/** Finish a hex draft of picker id on value before the caller lets the picker edit another one: when
 * the field lost the focus, or a press outside the popup is about to take it. True when value changed. */
bool cui__color_picker_commit(cui_ctx *ui, cui_id id, cui_color *value) {
    cui__color_state *st = cui_state(ui, id, sizeof *st);
    if (!st->editing || !st->pending || cui_key_pressed(ui, CUI_KEY_ESCAPE)) return false;
    bool outside = (ui->mpressed[0] || ui->mpressed[1]) && ui->hot_layer != (id ^ 0xC010Eu);
    if (ui->focus == (id ^ 0x4E8F1u) && !outside) return false;
    st->pending = false;
    if (!cui__color_read_hex(st->hex, true, value)) return false;
    cui__rgb_to_hsv(*value, &st->h, &st->s, &st->v);
    st->last = *value;
    return true;
}

/** Draw the color trigger and reconcile its HSV controls with the caller's RGB. */
bool cui_color_picker(cui_ctx *ui, const char *id_str, cui_color *value) {
    cui_id id = cui_make_id(ui, id_str);
    cui_id pid = id ^ 0xC010Eu, fid = id ^ 0x4E8F1u;
    cui__color_state *st = cui_state(ui, id, sizeof *st);
    cui_color old = *value;
    bool escape = cui_key_pressed(ui, CUI_KEY_ESCAPE), focused = false, picked = false;   /* the popup takes the key */
    bool replaced = !st->init || old.r != st->last.r || old.g != st->last.g || old.b != st->last.b;   /* by the app */
    if (replaced) {
        cui__rgb_to_hsv(old, &st->h, &st->s, &st->v);
        st->init = true;
    }
    cui_popup *p = cui__popup_get(ui, pid, true);
    cui_interact r = cui__interact(ui, id, CUI_IF_FOCUSABLE);
    if (r.clicked && p) {
        cui__popup_set(ui, pid, !p->open);
        p->at_mouse = false;
        cui__rgb_to_hsv(*value, &st->h, &st->s, &st->v);
    }
    float *hv = cui_state(ui, id ^ 1u, sizeof(float));
    cui__tween(ui, hv, r.hovered ? 1.0f : 0.0f, CUI__T_HOVER);
    int i = cui__node_new(ui, id);
    cui_node *n = &ui->nodes[i];
    n->dir = CUI_ROW; n->align = CUI_ALIGN_CENTER; n->gap = 8;
    float h = cui__control_height(ui, CUI_SIZE_MD);
    n->h = CUI_PX(h); n->pad[1] = CUI__FIELD_PAD; n->pad[3] = 6;
    n->radius = CUI_CORNERS(CUI__R_CONTROL(ui, h));
    n->bg = CUI_C(ui, SURFACE);
    n->border = 1;
    n->border_color = cui__control_edge(ui, *hv);
    n->self_align = CUI__ALIGN_NOSTRETCH;
    cui__mark_interactive(ui, i, CUI_IF_FOCUSABLE);
    if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
    cui__open(ui, i);
    int sw = cui__leaf(ui, 0, CUI_PX(24), CUI_PX(24));
    ui->nodes[sw].bg = *value;
    ui->nodes[sw].radius = CUI_CORNERS(12);
    ui->nodes[sw].border = 1;
    ui->nodes[sw].border_color = cui__rgba(0, 0, 0, 30);
    int t = cui__text_node(ui, cui__frame_printf(ui, "#%02X%02X%02X", value->r, value->g, value->b), -1, CUI_FONT_MONO,
                           cui__fs(ui, ui->theme.text_body), CUI_C(ui, FOREGROUND), false);
    ui->nodes[t].line_height = 1.3f;
    cui__close(ui);
    cui__focus_ring(ui, i, r.focus_visible ? 1.0f : 0.0f);
    ui->last_id = id;
    bool disabled = cui_is_disabled(ui);   /* asked here: a closing popup disables its own content */
    bool built = cui__popup_begin(ui, pid, id, CUI_PLACE_BOTTOM_START, 240, 12, 12, false);
    if (ui->focus == fid && !(p && p->open)) {   /* closed with Escape: hand the focus back, as the field may not be built again */
        ui->focus = disabled ? 0 : id;
        ui->edit = NULL;
    }
    if (built) {
        cui_id svid = cui_make_id(ui, "#sv"), hid = cui_make_id(ui, "#hue");
        cui_interact sr = cui__interact(ui, svid, CUI_IF_DRAG);
        cui_interact hr = cui__interact(ui, hid, CUI_IF_DRAG);
        cui_rect svr = cui__prev_rect(ui, svid), hrr = cui__prev_rect(ui, hid);
        if (sr.active && ui->mdown[0] && svr.w > 0) {
            st->s = cui__clampf((ui->mx - svr.x) / svr.w, 0, 1);
            st->v = 1 - cui__clampf((ui->my - svr.y) / svr.h, 0, 1);
        }
        if (hr.active && ui->mdown[0] && hrr.w > 0) st->h = cui__clampf((ui->mx - hrr.x) / hrr.w, 0, 0.9999f) * 360.0f;
        if ((sr.active || hr.active) && ui->mdown[0]) {
            *value = cui__hsv(st->h, st->s, st->v);
            value->a = old.a;
            picked = true;
        }
        int svn = cui__leaf(ui, svid, CUI_FILL, CUI_PX(150));
        cui__mark_interactive(ui, svn, 0);
        cui__sv_paint *sp = cui__frame_alloc(ui, sizeof *sp);
        sp->h = st->h; sp->s = st->s; sp->v = st->v;
        ui->nodes[svn].paint = cui__paint_sv;
        ui->nodes[svn].paint_data = sp;
        ui->nodes[svn].radius = CUI_CORNERS(10);
        int hn = cui__leaf(ui, hid, CUI_FILL, CUI_PX(14));
        cui__mark_interactive(ui, hn, 0);
        float *hp = cui__frame_alloc(ui, sizeof(float));
        *hp = st->h;
        ui->nodes[hn].paint = cui__paint_hue;
        ui->nodes[hn].paint_data = hp;
        static const uint32_t presets[8] = { 0x111111, 0x7747ff, 0x0562ef, 0x00864b, 0xf3ad20, 0xc25300, 0xd1403a, 0xd23286 };
        int row = cui__node_new(ui, 0);
        ui->nodes[row].dir = CUI_ROW; ui->nodes[row].justify = CUI_JUSTIFY_BETWEEN;
        cui__open(ui, row);
        for (int k = 0; k < 8; k++) {
            cui_id cid = cui__hash(&k, sizeof k, pid);
            cui_interact cr = cui__interact(ui, cid, 0);
            int c = cui__leaf(ui, cid, CUI_PX(22), CUI_PX(22));
            cui_color pc = CUI_RGB(presets[k]);
            ui->nodes[c].bg = pc;
            ui->nodes[c].radius = CUI_CORNERS(11);
            bool same = pc.r == value->r && pc.g == value->g && pc.b == value->b;
            if (same) { ui->nodes[c].border = 2; ui->nodes[c].border_color = CUI_C(ui, SURFACE_RAISED); ui->nodes[c].elevation = CUI_ELEVATION_RESTING; }
            cui__mark_interactive(ui, c, 0);
            if (cr.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
            if (cr.clicked) { pc.a = old.a; *value = pc; cui__rgb_to_hsv(pc, &st->h, &st->s, &st->v); picked = true; }
        }
        cui__close(ui);
        /* the color as text. Six digits apply while they are typed; three do on Enter or when the
         * field loses focus, as they may be the first half of six */
        if (!st->editing) snprintf(st->hex, sizeof st->hex, "#%02X%02X%02X", value->r, value->g, value->b);
        cui_input_opts io;
        memset(&io, 0, sizeof io);
        io.size = CUI_SIZE_SM;
        io.placeholder = "#RRGGBB";
        ui->tf_override = true; ui->tf_font = CUI_FONT_MONO; ui->tf_size = cui__fs(ui, ui->theme.text_sm);
        /* entering the field selects the color, so that typing or pasting replaces it: at once with the
         * keyboard, as text can come in the same frame, and after the click with the mouse */
        bool by_key = ui->focus == fid && !st->editing && !ui->mpressed[0] && !ui->mdown[0];
        if (by_key) ui->tf_select_all = fid;
        int fl = cui__text_field(ui, fid, st->hex, sizeof st->hex, &io, false, 0, NULL);
        int fn = ui->nodes[cui__current(ui)].last;
        if (fn >= 0) ui->nodes[fn].direction = CUI_DIRECTION_LTR;
        focused = ui->focus == fid;
        if ((fl & CUI_FOCUSED) && !by_key) st->entered = true;   /* a drag selects its own part */
        if (st->entered && !ui->mdown[0]) {
            cui_edit_state *edit = cui_state(ui, fid, sizeof *edit);
            if (focused && edit->cursor == edit->anchor) { ui->tf_select_all = fid; cui_request_redraw(ui); }
            st->entered = false;
        }
        if (fl & CUI_CHANGED) {
            st->pending = !cui__color_read_hex(st->hex, false, value);
            if (!st->pending) cui__rgb_to_hsv(*value, &st->h, &st->s, &st->v);
        }
        if (fl & CUI_SUBMITTED) { ui->tf_select_all = fid; focused = false; }   /* ends the draft, though the focus stays */
        cui__popup_end(ui);
        ui->last_id = id;
    }
    if (st->editing && !focused) {
        /* a draft typed for a color that the app has just replaced is not for the new one */
        if (st->pending && !escape && !picked && !replaced && cui__color_read_hex(st->hex, true, value)) cui__rgb_to_hsv(*value, &st->h, &st->s, &st->v);
        snprintf(st->hex, sizeof st->hex, "#%02X%02X%02X", value->r, value->g, value->b);
        cui_edit_state *edit = cui_state(ui, fid, sizeof *edit);
        edit->cursor = edit->anchor = (int)strlen(st->hex);
        edit->scroll_x = 0;
        st->pending = false;
        cui_request_redraw(ui);   /* the field was built with the draft: show the color next frame, even when idle */
    }
    st->editing = ui->focus == fid;
    st->last = *value;
    return memcmp(&old, value, sizeof old) != 0;
}

/* ------------------------------------------------------------------------ */
/* Command palette                                                          */
/* ------------------------------------------------------------------------ */

typedef struct { char query[1024]; int highlight; bool was_open; cui_spring t; } cui__palette_state;   /* query: room for a pasted URL */

static int cui__fuzzy(const char *text, const char *q) {
    /* subsequence match; higher is better, -1 = no match */
    if (!q || !*q) return 1;
    int score = 0, run = 0;
    const char *t = text;
    for (const char *c = q; *c; c++) {
        char qc = (*c >= 'A' && *c <= 'Z') ? *c + 32 : *c;
        if (qc == ' ') continue;
        bool found = false;
        while (*t) {
            char tc = (*t >= 'A' && *t <= 'Z') ? *t + 32 : *t;
            bool word_start = t == text || t[-1] == ' ';
            t++;
            if (tc == qc) { found = true; run++; score += 1 + run + (word_start ? 3 : 0); break; }
            run = 0;
        }
        if (!found) return -1;
    }
    return score;
}

/** The search text while the palette is open; reset when it opens again. */
const char *cui_command_palette_query(cui_ctx *ui) {
    cui__palette_state *st = cui_state(ui, cui_make_id(ui, "#command-palette"), sizeof *st);
    return st->was_open ? st->query : "";
}

/** Keep the exit transition visible without accepting commands from it. */
int cui_command_palette(cui_ctx *ui, bool *open, const cui_command *cmds, int count) {
    cui_id id = cui_make_id(ui, "#command-palette");
    cui__palette_state *st = cui_state(ui, id, sizeof *st);
    bool is_open = open && *open;
    if (is_open && !st->was_open) { st->query[0] = 0; st->highlight = 0; }
    st->was_open = is_open;
    if (is_open) cui__spring(ui, &st->t, 1.0f, CUI__SPRING_ENTER);
    else cui__spring(ui, &st->t, 0.0f, CUI__SPRING_EXIT);
    if (!is_open && st->t.x <= 0.01f) { st->t.x = 0; st->t.v = 0; return -1; }
    float t = cui__clampf(st->t.x, 0, 1);
    int chosen = -1;
    cui_id scrim_id = id ^ 0x5C819u;
    if (is_open) {
        if (cui_key_pressed(ui, CUI_KEY_ESCAPE)) { *open = false; ui->kpressed[CUI_KEY_ESCAPE] = 0; }
    }
    cui_interact scrim_r = cui__interact(ui, scrim_id, 0);
    if (is_open && scrim_r.clicked && !scrim_r.keyboard_activate) *open = false;
    is_open = open && *open && !cui_is_disabled(ui);
    if (is_open) ui->modal = (cui_modal_layer){ id, 0x7FFF0000 };
    int root = cui__float_begin(ui, id, 0x7FFF0000, 0, CUI__PLACE_FULL, 0);
    cui_node *rn = &ui->nodes[root];
    rn->id = scrim_id;
    rn->bg = cui_alpha(CUI_C(ui, SCRIM), t * 0.7f);
    rn->flags |= CUI_NF_BLOCKER | CUI_NF_INTERACTIVE;
    rn->dir = CUI_STACK; rn->align = CUI_ALIGN_CENTER; rn->justify = CUI_JUSTIFY_START;
    rn->pad[0] = CUI_MAX(24.0f, ui->vh * 0.14f);
    if (!is_open) cui_push_disabled(ui, true);
    cui_push_id(ui, "#palette");
    int panel = cui__node_new(ui, id ^ 0x9A4Eu);
    cui_node *pn = &ui->nodes[panel];
    pn->w = CUI_PX(CUI_MIN(580.0f, ui->vw - 32));
    pn->bg = CUI_C(ui, SURFACE_RAISED);
    pn->border = 1;
    pn->border_color = cui__float_edge(ui, 0.07f);
    pn->radius = CUI_CORNERS(ui->theme.radius_panel);
    pn->elevation = CUI_ELEVATION_FLOATING;
    pn->flags |= CUI_NF_HIT_OPAQUE | CUI_NF_CLIP;
    pn->opacity = t;
    pn->scale = CUI__ENTER_SCALE + (1.0f - CUI__ENTER_SCALE) * t;
    pn->ty = (1 - t) * -8;
    cui__open(ui, panel);
    /* search */
    int sr = cui__node_new(ui, 0);
    ui->nodes[sr].pad[0] = ui->nodes[sr].pad[2] = 8; ui->nodes[sr].pad[1] = ui->nodes[sr].pad[3] = 10;
    cui__open(ui, sr);
    cui_input_opts io;
    memset(&io, 0, sizeof io);
    io.placeholder = "Type a command or search";
    io.size = CUI_SIZE_LG;
    cui_id qid = cui_make_id(ui, "#query");
    if (is_open) ui->focus = qid;
    int f = cui__text_field(ui, qid, st->query, sizeof st->query, &io, false, 1, CUI_ICON_SEARCH);
    if (f & CUI_CHANGED) st->highlight = 0;
    cui__close(ui);
    int sep = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
    ui->nodes[sep].bg = CUI_C(ui, BORDER);
    /* filtered list */
    int *order = cui__frame_alloc(ui, sizeof(int) * (size_t)(count > 0 ? count : 1));
    int *scores = cui__frame_alloc(ui, sizeof(int) * (size_t)(count > 0 ? count : 1));
    int n = 0;
    for (int k = 0; k < count; k++) {
        int s = cui__fuzzy(cmds[k].title, st->query);
        if (s < 0) continue;
        order[n] = k; scores[n] = s; n++;
    }
    if (st->query[0]) {
        for (int a = 1; a < n; a++) {
            int o2 = order[a], s2 = scores[a], b = a - 1;
            while (b >= 0 && scores[b] < s2) { order[b + 1] = order[b]; scores[b + 1] = scores[b]; b--; }
            order[b + 1] = o2; scores[b + 1] = s2;
        }
    }
    if (is_open && n > 0) {
        if (cui_key_pressed(ui, CUI_KEY_DOWN)) st->highlight = (st->highlight + 1) % n;
        if (cui_key_pressed(ui, CUI_KEY_UP)) st->highlight = (st->highlight + n - 1) % n;
        if (st->highlight >= n) st->highlight = n - 1;
    }
    cui_box sb;
    memset(&sb, 0, sizeof sb);
    sb.max_height = 340;
    sb.pad = 6;
    cui_id list_id = cui_make_id(ui, "#list");
    cui__scroll_begin_ex(ui, list_id, &sb, false);
    ui->nodes[cui__current(ui)].h = CUI_FIT;
    const char *last_group = NULL;
    for (int j = 0; j < n; j++) {
        const cui_command *c = &cmds[order[j]];
        if (!st->query[0] && c->group && (!last_group || strcmp(last_group, c->group) != 0)) {
            int gl = cui__node_new(ui, 0);
            ui->nodes[gl].pad[0] = j == 0 ? 4 : 10; ui->nodes[gl].pad[2] = 4; ui->nodes[gl].pad[3] = 10;
            cui__open(ui, gl);
            int gt = cui__text_node(ui, c->group, -1, CUI_FONT_MEDIUM, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_MUTED), false);
            ui->nodes[gt].line_height = 1.3f;
            cui__close(ui);
            last_group = c->group;
        }
        cui_id cid = cui__hash(&order[j], sizeof(int), id);
        cui_interact r = cui__interact(ui, cid, 0);
        if (r.hovered && (ui->mx != ui->pmx || ui->my != ui->pmy)) st->highlight = j;
        bool hl = st->highlight == j;
        int it = cui__node_new(ui, cid);
        cui_node *in = &ui->nodes[it];
        in->dir = CUI_ROW; in->align = CUI_ALIGN_CENTER; in->gap = 12;
        in->h = CUI_PX(40); in->pad[1] = 12; in->pad[3] = 12;
        in->radius = CUI_CORNERS(ui->theme.radius_panel - 6);
        in->bg = hl ? CUI_C(ui, ACTIVE) : cui__rgba(0, 0, 0, 0);
        cui__mark_interactive(ui, it, 0);
        if (r.hovered) cui__set_cursor(ui, CUI_CURSOR_HAND);
        cui__open(ui, it);
        if (c->icon) cui__icon_node(ui, c->icon, 16, hl ? CUI_C(ui, FOREGROUND) : CUI_C(ui, TEXT_SECONDARY));
        int tt = cui__text_node(ui, c->title, -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body + 0.5f), CUI_C(ui, FOREGROUND), false);
        ui->nodes[tt].line_height = 1.3f;
        ui->nodes[tt].w = CUI_FILL;
        if (c->shortcut) cui_kbd(ui, c->shortcut);
        cui__close(ui);
        if (is_open && hl && cui__has_prev_rect(ui, cid)) {
            /* keep the highlighted row visible */
            cui_scroll_state *ss = cui_state(ui, list_id, sizeof *ss);
            cui_rect rr = cui__prev_rect(ui, cid), lr = cui__prev_rect(ui, list_id);
            if (cui_key_pressed(ui, CUI_KEY_DOWN) || cui_key_pressed(ui, CUI_KEY_UP)) {
                if (rr.y + rr.h > lr.y + lr.h) ss->ty += rr.y + rr.h - (lr.y + lr.h) + 6;
                if (rr.y < lr.y) ss->ty -= lr.y - rr.y + 6;
            }
        }
        if (is_open && (r.clicked || (hl && cui_key_pressed(ui, CUI_KEY_ENTER)))) chosen = order[j];
    }
    if (n == 0) {
        int e = cui__node_new(ui, 0);
        ui->nodes[e].pad[0] = ui->nodes[e].pad[2] = 28;
        ui->nodes[e].align = CUI_ALIGN_CENTER;
        cui__open(ui, e);
        cui__text_node(ui, "No results found", -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_body), CUI_C(ui, TEXT_MUTED), false);
        cui__close(ui);
    }
    cui__scroll_end_ex(ui);
    /* footer hints */
    int sep2 = cui__leaf(ui, 0, CUI_FILL, CUI_PX(1));
    ui->nodes[sep2].bg = CUI_C(ui, BORDER);
    int foot = cui__node_new(ui, 0);
    ui->nodes[foot].dir = CUI_ROW; ui->nodes[foot].gap = 16;
    ui->nodes[foot].flags |= CUI_NF_ROW_WRAP;   /* a phone: the hints take two lines rather than cut to "Na..." */
    ui->nodes[foot].pad[0] = ui->nodes[foot].pad[2] = 10; ui->nodes[foot].pad[3] = ui->nodes[foot].pad[1] = 14;
    ui->nodes[foot].bg = CUI_C(ui, SURFACE_MUTED);
    ui->nodes[foot].radius.bl = ui->nodes[foot].radius.br = ui->theme.radius_panel - 1;
    cui__open(ui, foot);
    const char *hints[3][2] = { { "\xe2\x86\x91 \xe2\x86\x93", "Navigate" }, { "\xe2\x86\xb5", "Select" }, { "Esc", "Close" } };
    for (int k = 0; k < 3; k++) {
        int hrow = cui__node_new(ui, 0);
        ui->nodes[hrow].dir = CUI_ROW; ui->nodes[hrow].gap = 6;
        cui__open(ui, hrow);
        cui_kbd(ui, hints[k][0]);
        int ht = cui__text_node(ui, hints[k][1], -1, CUI_FONT_BODY, cui__fs(ui, ui->theme.text_sm), CUI_C(ui, TEXT_SECONDARY), false);
        ui->nodes[ht].line_height = 1.3f;
        cui__close(ui);
    }
    cui__close(ui);
    cui__close(ui);  /* panel */
    cui_pop_id(ui);
    if (!is_open) cui_pop_disabled(ui);
    cui__float_end(ui);
    if (chosen >= 0 && open) { *open = false; ui->kpressed[CUI_KEY_ENTER] = 0; }
    if (!open || !*open) st->was_open = false;   /* closed by this call: the query reads "", and reopening starts empty */
    return chosen;
}

/* ------------------------------------------------------------------------ */
/* Frame hooks                                                              */
/* ------------------------------------------------------------------------ */

void cui__widgets_begin_frame(cui_ctx *ui) {
    ui->pb_depth = 0;
    ui->mb_depth = 0;
    ui->vl_depth = 0;
    ui->acc_depth = 0;
    ui->tree_depth = 0;
    ui->button_group_depth = 0;
    ui->building.reorder = NULL;
    ui->dialog_depth = 0;
    ui->building.split = NULL;
    ui->building.table = NULL;
}

void cui__widgets_end_frame(cui_ctx *ui) {
    /* close any scopes left open by early returns */
    while (ui->pb_depth > 0) cui__popup_end(ui);
    cui__toasts_render(ui);
    cui__tooltip_render(ui);
    ui->pmx = ui->mx;
    ui->pmy = ui->my;
}
