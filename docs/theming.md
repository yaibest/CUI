# Theming

CUI ships one carefully tuned look in two modes and eight accents. Most apps never need more than that, but every value is open to change.

## Light, dark and accents

```c
cui_set_theme(ui, CUI_THEME_DARK);          /* or CUI_THEME_LIGHT */
cui_set_accent(ui, CUI_ACCENT_BLUE);        /* NEUTRAL, VIOLET, BLUE, GREEN, AMBER, ORANGE, CORAL, ROSE */
```

Both changes animate: every color blends over about 300 ms in OKLab, so the whole interface fades from one theme to the other instead of flashing. You can also pick them up front:

```c
cui_app_create(&(cui_app_desc){ .theme = CUI_THEME_DARK, .accent = CUI_ACCENT_GREEN });
cui_app_create(&(cui_app_desc){ .follow_system_theme = true });   /* Windows and macOS */
```

A theme switcher with Light, Dark and System changes this while the app runs. `cui_app_follow_system_theme(NULL, false)` stops following, so the `cui_set_theme` you call next lasts; `cui_app_follow_system_theme(NULL, true)` applies the system's setting at once and follows it again. `NULL` is the running app, as in a `cui_app_run` callback; pass the app itself when more than one is open.

| Neutral, light | Green, dark |
|---|---|
| ![](images/overview-light.png) | ![](images/overview-green-dark.png) |

The neutral accent is near black in light mode and near white in dark mode. The colored accents are tuned per mode so text and controls keep their contrast.

## Semantic colors

Components never use raw colors. They use tokens, and so should your own boxes and text, so they follow the theme:

| Role | Tokens |
|---|---|
| Page and surfaces | `CUI_COLOR_BACKGROUND`, `SURFACE`, `SURFACE_RAISED`, `SURFACE_MUTED` |
| Text | `CUI_COLOR_FOREGROUND`, `TEXT_SECONDARY`, `TEXT_MUTED` |
| Lines | `CUI_COLOR_BORDER`, `BORDER_SUBTLE`, `BORDER_STRONG` |
| Accent | `CUI_COLOR_ACCENT`, `ACCENT_STRONG`, `ACCENT_SUBTLE`, `ACCENT_FOREGROUND` |
| Status | `CUI_COLOR_SUCCESS`, `WARNING`, `DANGER`, `INFO` |
| Interaction | `CUI_COLOR_HOVER`, `CUI_COLOR_SCRIM` |
| Charts | `CUI_COLOR_SERIES(0..5)` |

```c
cui_box(ui, .bg = CUI_COLOR_SURFACE_MUTED, .border = 1, .radius = 12, .pad = 16) {
    cui_text(ui, "Muted panel", .color = CUI_COLOR_TEXT_SECONDARY);
}
```

Tokens are ordinary `cui_color` values with a marker, so they work anywhere a color does. To get the concrete color, call `cui_color_of(ui, CUI_COLOR_ACCENT)` or `cui_token_color(ui, CUI_TOKEN_ACCENT)`.

The six series colors (blue, orange, aqua, violet, yellow and magenta, rotated so the first sits nearest the accent hue) share one lightness in each mode, so no series is louder than another; their order keeps neighbours apart under color blindness.

Spend the accent with intent: the selected item, the one series that matters, progress, focus. Status colors are for status only, always paired with a label or an icon.

## Customizing

`cui_theme_get` returns the live theme. Change what you like; it applies on the next frame.

```c
cui_theme *t = cui_theme_get(ui);
t->radius_control = 18;          /* pill shaped buttons and inputs (default 10) */
t->radius_panel = 20;            /* menus, popovers (14) */
t->radius_surface = 26;          /* cards, dialogs (18) */
t->control_md = 32;              /* denser controls (36) */
t->text_body = 14;               /* body text size (13) */
t->font_scale = 1.1f;            /* scale all text */
t->colors[CUI_TOKEN_ACCENT] = cui_oklch(0.62f, 0.19f, 145, 1);   /* your brand color */
```

`cui_set_theme` and `cui_set_accent` rebuild the colors but keep your radii, motion, font scale and spacing. To build a theme from scratch, fill all of `colors`.

### Button and inspector spacing

For a denser tool panel, reduce the spacing and the medium control height together:

```c
cui_theme *t = cui_theme_get(ui);
t->spacing = 0.6f;
t->control_md = 28;
```

`spacing` multiplies the padding and gaps that buttons and the property inspector set internally.
CUI rounds each result to whole points. At 0.6, a medium button's side padding goes from 14 to 8
points and its icon gap from 6 to 4. The default is 1. A zero value also means 1.

In a two-column inspector, `control_md` sets the minimum row height. The divider stays in the
middle of the scaled gap between labels and editors. Other components do not yet use `spacing`.
Dimensions you supply, such as a row's `.gap`, a column's `.pad` or a button's `.width`, stay as written.

| Light | Dark |
|---|---|
| ![Dense buttons](images/components/buttons-dense.png) | ![Dense buttons](images/components/buttons-dense-dark.png) |
| ![Dense inspector](images/components/inspector-dense.png) | ![Dense inspector](images/components/inspector-dense-dark.png) |

### Color helpers

For a theme of your own in both modes, give CUI a builder. It runs after CUI fills a theme for a mode and accent (at start, and on every `cui_set_theme` and `cui_set_accent`), so a light/dark switch animates into your colors the same way it does into CUI's:

```c
static void my_theme(cui_theme *t, cui_theme_mode mode, cui_accent accent, void *user) {
    (void)accent; (void)user;
    t->colors[CUI_TOKEN_BACKGROUND] = mode == CUI_THEME_DARK ? CUI_RGB(0x15171c) : CUI_RGB(0xe9ebef);
    t->radius_control = 6;
}
cui_set_theme_builder(ui, my_theme, NULL);   /* NULL goes back to CUI's themes */
```

Color helpers work in OKLab, like CSS `color-mix(in oklab)`:

```c
cui_color brand = cui_oklch(0.58f, 0.16f, 265, 1);     /* lightness 0..1, chroma, hue in degrees, alpha */
cui_color hover = cui_mix(brand, CUI_RGB(0xffffff), 0.12f);
cui_color faint = cui_alpha(brand, 0.15f);
cui_color hex   = CUI_RGB(0x7747ff);
```

### Menus

`t->menu` (`cui_menu_look`) sets how menus look: context menus, `cui_menu`, and the lists that use menu items. Every field at 0 (a color with alpha 0) keeps CUI's look, so set only what you change. For menus like a desktop's system menus, dense and answering a click at once:

```c
t->menu = (cui_menu_look){
    .row_h = 24, .pad = 5, .min_w = 160, .item_pad = 10, .separator_h = 9, .radius = 8,
    .highlight = t->colors[CUI_TOKEN_ACCENT],               /* the highlighted item: an accent band */
    .highlight_fg = t->colors[CUI_TOKEN_ACCENT_FOREGROUND], /* with its text, icon and shortcut on it */
    .instant = true,                                        /* no fade, scale or slide; the highlight jumps */
    .check_left = true,                                     /* a check column at the items' left */
};
```

`highlight` lights every kind of item the same way: plain menu items, `cui_multi_select`'s rows and the model picker's. For a highlight that looks like a hovered row of the app's lists instead of a band, give it the lists' hover color and leave `highlight_fg` at 0, so the text keeps its own color.

A context menu opened at the pointer is as wide as its items (at least `min_w`); a menu opened from a button is at least as wide as the button.

### Code

`t->code` (`cui_code_look`) sets the surfaces code is shown on. A color with alpha 0 keeps CUI's: in dark mode `SURFACE` a little toward `BACKGROUND`, in light mode `SURFACE_MUTED`. An app whose theme has an editor color of its own sets them, so a diff looks like its editor:

```c
t->code = (cui_code_look){
    .editor_bg = editor,      /* where code is worked on: cui_code_editor, cui_diff_view, cui_hex_view */
    .block_bg = group,        /* code among other content: cui_code_block (and markdown's), cui_json_view */
    .inline_bg = chip,        /* markdown's `inline code`, also when the markdown has a color of its own */
};
```

The colors ease with the rest of the theme when it changes. The lines a diff adds and removes keep their tints of `SUCCESS` and `DANGER` over the surface.

## Typography

| Role | Font | Used for |
|---|---|---|
| `CUI_FONT_BODY` | Inter Regular | Body text, controls |
| `CUI_FONT_MEDIUM` | Inter Medium | Labels, buttons, headings under 28 pt |
| `CUI_FONT_DISPLAY` | Geist Medium | Headings from 28 pt, big numbers |
| `CUI_FONT_MONO` | Geist Mono | Code |
| `CUI_FONT_ICONS` | Lucide | Icons |

The embedded fonts cover Latin, Latin-1 and Latin Extended-A plus common symbols. Replace a role or add fallbacks for other scripts:

```c
cui_font brand = cui_font_load_file(ui, "fonts/MyBrand-Regular.ttf");
cui_font_set_role(ui, CUI_FONT_BODY, brand);

cui_font cjk = cui_font_load_file(ui, "fonts/NotoSansCJK-Regular.otf");
cui_font_add_fallback(ui, CUI_FONT_BODY, cjk);      /* missing glyphs come from here */
cui_font_add_fallback(ui, CUI_FONT_MEDIUM, cjk);
```

For the CJK font the system already has, `cui_font_add_system_fallback(ui)` loads it and adds it to the body, medium, display and mono roles in one call; see [Text in other languages](integration.md#text-in-other-languages).

Text is kerned by the font's kerning pairs and tracked a little by size (looser when small, tighter when large, tuned for the embedded fonts). `cui_font_set_plain_advances(ui, font, true)` lays a font's text out by the glyphs' advances alone, with neither, for an app that matches an editor that draws its interface text that way; set it right after loading the font.

A collection (`.ttc`) holds several faces, such as the Simplified and Traditional Chinese versions of one family in each weight. `cui_font_load_file` loads the first; `cui_font_load_memory_face` loads the one you name by its index. System CJK collections run to tens of megabytes, so map the file into memory rather than reading it, and keep the mapping alive as long as the font:

```c
/* data, size: the file mapped read-only (mmap, MapViewOfFile) */
cui_font sc = cui_font_load_memory_face(ui, data, size, false, 2);   /* -1 when there is no face 2 */
```

To cover every script without knowing them in advance, ask the system for a font only when a character turns up that no loaded font has. `cui_missing_glyphs` reports each such character once; load fonts for them before the frame is built, and the frame draws them. Glyph lookup tries a font, then its fallbacks, then every loaded font, so a font loaded this way needs no `cui_font_add_fallback`:

```c
uint32_t cps[32];
int n = cui_missing_glyphs(ui, cps, 32);
for (int i = 0; i < n; i++) {
    /* the system's font for cps[i]: CTFontCreateForString, IDWriteFontFallback, FcFontSort */
    my_load_system_font_for(ui, cps[i]);
}
```

Text is rasterized with subpixel positioning and kerning at the exact pixel size of the display, so it stays crisp at 100%, 150% and 200%.

## Motion

Animations are springs. Values that report state (a switch thumb, a progress bar, a panel height) land without overshoot. Small feedback (presses, highlights) gets a little life. Exits are faster than entrances.

```c
cui_set_reduced_motion(ui, true);    /* snap to final states; keep feedback */
cui_theme_get(ui)->motion = 2.0f;    /* slow motion, handy when designing */
```

Respect your users' system setting by passing it in at startup.

## Floating panels and fields

`t->over` (`cui_float_look`) is the look of what floats over the window: menus, popovers, hover cards, dialogs, sheets, toasts and the command palette. `edge` is the line round them and `rule` a menu's separator; `flat` leaves out the lighter line along the top edge in dark mode, for an `edge` that is clear enough alone; `tooltip` makes tooltips small panels of the same kind instead of the theme's inverse. `t->field` (`cui_field_look`) is the look of boxed text fields: their fill, their line at rest, hovered and with the keyboard, and `ring`, 3 points outside the line of the field that has the keyboard. `t->shadow_dialog` gives dialogs, sheets and bare modals a deeper shadow than menus have. Every field at 0 (a color with alpha 0) keeps CUI's look.

```c
t->over = (cui_float_look){ .edge = CUI_RGB(0x5c626e), .rule = CUI_RGB(0x3c414b), .flat = true, .tooltip = true };
t->field = (cui_field_look){ .bg = t->colors[CUI_TOKEN_BACKGROUND], .edge = CUI_RGB(0x505661), .edge_focus = t->colors[CUI_TOKEN_ACCENT],
                             .ring = cui_alpha(t->colors[CUI_TOKEN_ACCENT], 0.24f) };
t->shadow_dialog[0] = (cui_shadow){ .y = 20, .blur = 48, .alpha = 0.45f };
```

## Shadows

Only floating layers (menus, popovers, dialogs, toasts) cast shadows. Cards rest on a border. The three elevations come from the theme and are tuned separately for light and dark:

```c
cui_box(ui, .elevation = CUI_ELEVATION_RAISED, .bg = CUI_COLOR_SURFACE_RAISED, .radius = 16) { ... }
t->shadow_floating[0] = (cui_shadow){ .y = 24, .blur = 60, .alpha = 0.14f };
```
