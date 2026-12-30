# CUI in ycode

- Upstream: https://github.com/yappologistic/CUI (MIT, see `LICENSE`).
- This is the `yaibest` branch (named `ycode` until 2026-12-20; a ruleset now refuses pushes to `ycode`) of yaibest's fork (https://github.com/yaibest/CUI); `main` follows upstream. ycode (`third_party/cui`) and YRemote use it as a git submodule (2026-12-19).
- The branch starts at upstream release 1.4 (`e0124ea`, 2026-11-11, "instruments"). Its first commit is everything ycode had changed when it began keeping CUI in its own repository (2026-11-27); every commit after it is one of ycode's, split out of ycode's history, or a merge of upstream. The last merge: `f6e58e6` (2026-12-28, after 1.6). `git diff f6e58e6 yaibest` shows all of ycode's changes. Each has a line in `CHANGELOG.md` under "Unreleased" and its docs page, as `CLAUDE.md` asks.
- Its own tests build on their own: `cmake -S . -B build && cmake --build build -j8 && ctest --test-dir build` (`cui_test_window_state` fails on the development Mac for its window manager, not for a change).

## What ycode added

To take a newer upstream: merge it into this branch (`git merge`, never a rebase: ycode and YRemote pin commits of this branch), keep the CHANGELOG lines of both sides (ycode's stay under "Unreleased"), and write the merged commit above. Where upstream has made the same thing in the meantime, take upstream's and drop ycode's; the 2026-12-28 merge did so for: a modifier let go before the frame, the bracket and backslash keys, menus that scroll, fullscreen, the window layer under an app's own title bar on Windows.

| Change | Why ycode needs it |
|---|---|
| `cui_scroll_get` | rows built only in view |
| file browser: `.multi`, `cui_file_browser_selection`, `.drag`, `.rename`, `.generation`, `.select` | YRemote's two-pane file manager (its plan 13, T2) |
| `cui_paint_rtl` | YKit's painted parts (breadcrumb, segmented control) mirrored right to left |
| two-month range calendar: the months read once a frame (fix) | the frame its "previous month" arrow was pressed showed one month twice, each day twice under one id (YKit's gallery fuzzer found it) |
| `cui_input_preedit` (Cocoa, Win32, SDL2, X11) | input method text in place |
| a composition breaks before any of its characters when it wraps (`cui__text_wrap_ex`, `cui__edit_lines_composing`) (fix) | pinyin at the end of the composer's line dropped whole to the next line and jumped back when part of it was chosen |
| edited text wraps with every line full, without the pass against a lone last word (`cui__text_wrap_ex`); that pass knows words without spaces between them (`cui__span_breaks`) (fix) | a Chinese message with two spaces in it broke its lines a fifth of the composer's width early |
| `cui_selectable` | selecting and copying across markdown |
| `.line_marks` on the code editor | git changes and review notes in the gutter |
| `cui_font_load_memory_face` | one face of a `.ttc` (system CJK fonts) |
| `cui_missing_glyphs` | per-character system font fallback |
| `cui_syntax_span`, `.spans`, `.code_spans`, `cui_theme.syntax[]`, 13 more built-in languages | ycode's own highlighter and colors |
| twelve finer `cui_syntax_kind`s (`BUILTIN` … `WARNING`), `cui_theme.syntax[CUI_SYNTAX_SLOTS]` | a theme colors each of ycode's 21 token kinds on its own (docs/design/editor/custom-syntax.md, Y1) |
| `cui_app_desc.custom_titlebar`, `cui_app_drag_window` (Cocoa, Win32, X11), `cui_window_drag_area`, `cui_window_maximize_button` (over upstream's `cui_title_bar_hit_test`) | the app's own title bar (macOS transparent titlebar; Windows upstream's frame, snap layouts over our maximize button; X11 Motif borderless + `_NET_WM_MOVERESIZE` drag/edge resize) |
| `cui_set_theme_builder` | the app's theme animating with light/dark |
| `cui_font_set_plain_advances` | text widths like the editor it follows |
| `cui_app_desc.hidden` (no Dock, no focus on macOS) | silent self tests |
| `cui_draw_text_slanted` | a synthesized italic |
| `cui_markdown_opts.code_block` | the app's own code blocks |
| composer `.bg`, `.border_color`, `.radius`, `.flat`, `.tools` | the app's composer look |
| composer `.focus` | "continue" after reviewing a turn puts the caret in the message box |
| `cui_hovered_id` | hover known before a canvas is built |
| `cui_theme.menu` (`cui_menu_look`, with `check_left`, `max_h`); context menus as wide as their items | compact menus with no motion, ticks in a left column |
| `cui_theme.code` (`cui_code_look`: `editor_bg`, `block_bg`, `inline_bg`) | the diff, code blocks and inline code on the theme's own colors, not a mix of CUI's |
| `cui_strings.unchanged_line(s)` | a diff's folded rows in the interface language |
| a menu opened with the pointer starts with nothing highlighted (fix) | the first item no longer looks chosen |
| `cui_paint_overlay` | a cut row shown whole over its neighbours |
| `cui_input_opts.bare` | fields inside the app's own boxes |
| `cui_box.scale` | cards that grow in |
| `cui_popover_anchor` | a popover over a part painted in a canvas |
| `cui_tooltip_rect` | tooltips over status bar buttons, not the bar's middle |
| tooltip colors from `CUI_TOKEN_FOREGROUND` / `BACKGROUND` (fix) | the tooltip follows the app's theme, not a fixed neutral per mode |
| `cui_popover_opts.hover` / `.border` | a hover card that stays while the pointer is on it: selectable text and buttons, a level's border |
| `autofocus` on every appearance and when it turns on (fix) | popovers opened again get the keyboard |
| a theme switch brings every field (fix) | menus and syntax colors follow light/dark |
| popups close when the window loses focus; `cui_popover_keep_open` | menus and cards do not stay open behind other windows |
| popups clip what does not fit; anchored panels fit their side (fix) | cards never draw past their edge |
| macOS: double clicks in the title bar's band go to the app, not AppKit's zoom (fix) | buttons in the top bar clicked quickly no longer restore a zoomed window |
| macOS: the view never lets AppKit move the window (`mouseDownCanMoveWindow` NO) (fix) | a press on a top bar button that moves a little no longer drags (and unzooms) the window |
| `cui_canvas_opts.unclipped`: a canvas painting past its own box | the conversation's open tool runs: one guide line through the gaps between their rows |
| `cui_app_clipboard_image`, `cui_app_clipboard_files`, `CUI_COMPOSER_PASTE` | pictures and files pasted into the composer become the message's attachments |
| `cui_app_clipboard_image_raw`, `cui_clipboard_image_png`, `CUI_CLIP_*` | the same picture in two halves: the clipboard's bytes as they are (UI thread), made PNG on any thread (macOS TIFF, Windows CF_DIB), so a big screenshot's conversion leaves the UI thread (ycode U19) |
| `cui_composer_opts.button_size`, `.round_buttons` | the composer's attach and send buttons small and round |
| `cui_composer_opts.send_while_busy`, `CUI_COMPOSER_ALT` | follow-ups while the agent works: queued or steered into its turn |
| `CUI_COMPOSER_PREV` / `_NEXT`, `cui_composer_opts.caret_end` | Up and Down in the composer go through the thread's earlier messages |
| `CUI_COMPOSER_FOCUSED` | Cmd+S in the composer stashes the draft |
| `cui_composer_opts.attachment_images` | a pasted picture's chip shows it |
| `cui_popover_opts.motion`: a menu popover with motion although the menu look is instant | the composer's pickers (agent, mode, model, level) fade and grow in |
| a context menu closes on a press on the part it was opened on (fix) | the editor's menu goes when the editor is clicked |
| `cui_popover_opts.menu`, `.max_height`; the check column only in menus with a tick | the kit's menus from its own buttons; cards that grow past 420 |
| `cui_scroll_anchor`, `cui_scroll_stick_end`, `cui_scroll_jump`, `cui_scroll_info.user_dy` | the long chat: rows measured as they are built move nothing on screen, the end followed in the same layout, a jump with no glide, the person's scrolling told from the app's |
| `cui_modal` (a bare modal of a fixed size) | the settings window, the app's own large card |
| moving down a menu no longer leaves the item it left lit beside the new one (fix) | menus follow the pointer as the thread list does |
| `cui_multi_select`'s rows and the model picker's items use `cui_menu_look.highlight` | every item of a menu lit alike, with the lists' hover tint |
| debug builds report two interactive parts sharing an id in one frame | the sidebar's hide and show buttons, one id, took one click twice |
| macOS: the cursor set again when the pointer comes back into the view (fix) | the editor's I-beam and arrows right after leaving the window |
| `cui_markdown_blocks` (where the top-level blocks were laid out, with their first bytes) | the split view's source and preview scrolled together |
| `cui_selectable` takes in code blocks and tables (tab-separated) (fix) | the Markdown preview copies code and tables |
| `cui_markdown_opts.image` (a paragraph that is one picture is the app's) | the Markdown preview shows the pictures beside the file |
| `cui_code_block_fn` returns false to keep the built-in code block | the preview draws ```mermaid mind maps, other blocks stay CUI's |
| Word wrap between CJK characters, closing punctuation kept on its line (fix) | Chinese text in dialogs and descriptions broke only at spaces |
| A wrapping text's narrowest width breaks where its lines may break, CJK included (fix) | a Chinese setting description asked for a whole sentence's width and pushed the settings' cards past their padding |
| `cui_menu_keep_check_column` | the composer's model menu builds only its rows in view: its labels stay in place when the checked one scrolls away |
| `cui_menu_item_opts.icon_paint` | the composer's agent menus show each agent's mark before its name |
| `cui_diff_opts.notes` (`cui_diff_note`, `CUI_DIFF_ROW_NOTE`) | review notes shown under their lines in the diff tab (F8) |
| `cui_diff_opts.change_action` / `cui_diff_result.action` (a button on a change's first row); diff tokens that start with spaces drawn (fix) | staging one change from the diff tab; indented plain text no longer blank in the diff |
| `cui_markdown_opts.inline_image` (`cui_md_picture`) | pictures among words in the Markdown preview (badges, icons in a sentence; F10) |
| `cui_animate_ease` (a set time on the standard ease) | maximizing and restoring the C panel and the terminal moved most of the way in two frames and read as a hitch |
| text drawn before the glyph atlas grew in the same frame stays right (fix) | opening a file or the Markdown preview made the whole window flash once |
| `cui_selectable_where` (where the selection is, and whether it is still being dragged) | the chat's "Quote" floats under the selected text |
| `cui_selectable_lines` / `cui_selectable_bands`; the selection shown over boxes with a background (fix); `cui_table_opts.passive` (markdown tables) | the chat's code blocks, tables and bubbles are selected and copied with the text around them, a drag can start in them |
| `cui_composer_opts.opened`, `CUI_COMPOSER_OPEN` (a chip clicked) | a click on a pasted picture's chip shows it |
| `cui_input_opts.atoms`, `cui_composer_opts.atoms` / `.insert` / `.attachment_icons` / `.attachment_tips`, `CUI_COMPOSER_CHANGED` | a pasted picture's "[Image 1]" in the message, one piece; quotes as chips over the text |
| `cui_input_opts.atom_color`, `cui_composer_opts.atom_color` | the "@Name"s of roles and agents (and "[Image 1]") marked in the accent in the composer |
| `cui_scroll_stick_end` gives way to a move up (fix), `cui_scroll_info.target_y` | a chat that follows its reply lets the first wheel step and a trackpad take |
| `cui_scroll_hold`; a new markdown view wraps at the width around it at once (fix) | a reply being written no longer bobs the followed conversation down and up |
| `cui_text_opts.break_anywhere` | a command or path with a long unbroken word wraps in its block instead of widening the conversation or the approval card |
| `cui_scroll_hold` keeps its room for three seconds at most (fix) | a tool row folded by hand, or a running conversation reopened, no longer leaves a screen of empty room until the turn ends |
| a trailing new line is one empty line in a text area, not two (fix) | Shift+Enter at the end of the composer no longer leaves a blank line above the caret |
| `cui_app_quit_asked`, `cui_app_keep_running`, `cui_app_activate` | ⌘Q quits everything (the background too, asking first when it works) while closing the window only closes it; a second launch brings the window to the front |
| `cui_app_hide` (every backend; macOS: the Dock icon shows it again) | YRemote stays in its tray icon when its window is closed (it can be connected to meanwhile) |
| `cui_dock_opts.steady` / `.max_width` / `.scroll`, `cui_dock_item_opts.paint` | the project Dock along the status bar (batch 14): icons that grow by their place at rest, within the window, scrolling past the smallest size, each a project tile ycode paints |
| `cui_dock_opts.hold` / `.hold_x` | the bottom Dock with a tile's right-click menu open (2026-12-10): the tiles stay grown about the tile clicked while the pointer is on the menu |
| a text field's input method composition wraps, grows the field and scrolls into view as typed text does; the input method is told the composition's caret (fix) | a Chinese composition at the end of a full composer line was drawn past the edge and cut off |
| wheel input given in the middle of a frame goes to the innermost scroll area that can move, not to one that fits its content (fix) | the self tests' wheel over a conversation with a short code block in it (code blocks scroll sideways now) |
| `cui_canvas_opts.no_input` (a canvas that only paints; the pointer goes through) | the light running round the composer while its agent works, drawn over the composer's border without taking its clicks |
| `cui_draw_polyline_colors` | that light is one gradient stroke; lines drawn segment by segment left a darker tick at every joint |
| `cui_strings.month_year`, `.prev_month`, `.next_month`, `.prev_year`, `.next_year`, `.prev_years`, `.next_years`, `.choose_month`, `.choose_year`, `.back_to_days` (a calendar's title as the language writes it, the tooltips of its arrows and its title) | the usage page's period picker in Chinese: "2026年12月", "上个月" |
| `cui_popover_opts.bare` (a popover with no panel: no background, border or shadow, and no clipping) | the project Dock in a popover: its own rounded surface was framed a second time by the panel, and its growing icons were cut off |
| a hover popover stays open while the pointer is on a popover opened from inside it (fix) | the bottom project Dock (a hover popover) with a tile's hover card over it: moving onto the card closed the Dock |
| `cui_draw_border_beam` (the spotlight card's beam on any rectangle; the card calls it, shots byte-identical) | the composer's running light and the project tiles' drawn as that beam |
| `cui_app_desc.fixed_dt` (time advances a fixed step per frame, frames at that rate) | the website's recordings (`YCODE_RECORD`): animations at their true speed while every frame is read back |
| `cui_set_zoom`, `cui_zoom`, `cui_app_set_zoom` (the whole interface larger or smaller: fewer points, more pixels a point, pointer and drop positions divided, the text input rectangle multiplied; the window's minimum size and the macOS window buttons follow) | the interface size setting (80–150 %, ⌘= / ⌘- / ⇧⌘0) |
| `cui_markdown_opts.html` (a README's HTML: aligned `<div>`/`<p>`, `<table>` cells side by side, `<details>` that open and close, `<ul>`/`<ol>`, a bold `<th>`, `<img width>`; `cui_strings.details`, tags among words; comments and other tags hidden) | READMEs with HTML in the Markdown preview showed their tags as text |
| `cui_scroll_opts.strip` (a sideways strip: the up and down wheel moves it sideways, no scroll bar), `cui_scroll_to_x` | the tab strip with more tabs than fit scrolls smoothly by the pixel, its "⋯" menu and the ＋ after it staying put |
| a code block draws a token that starts with blanks after them (fix) | the Markdown preview's indented lines in a fenced block with no language no longer show blank |
| `cui_hover_card_rect` (`cui_hover_card_rect_begin`: the hover card over a rectangle, as `cui_tooltip_rect`; the hover card's opening and closing shared, `cui_hover_card` unchanged) | the status bar's remote environment: its path and round trips in full, with what they mean |
| `cui_file_drag_pos`, `cui_claim_dropped_files` (where files from the OS are dragged or were dropped; a drop taken by a target of the app's own) | the file tree takes files dropped on a folder (copied there), with the folder under the pointer marked while they are dragged |
| `CUI_FILE_LIST_PENDING` (a lister that answers later, asked every frame; the folder shown held 150 ms, then placeholders), `cui_file_browser_opts.waiting` / `.names_only`, `hidden` changed reads again, `cui_strings.files_*`, `cui_file_browser_result.pending`, `cui_file_browser_opts.place_list` (`cui_file_place`: path, label, icon, group heading) / `.no_size` / `.version` (the folder listed again when it changes, the selection kept) | adding a project on a remote environment: that machine's folders in the file browser, listed through its core (RK_BROWSE), in a window over the window |
| the composer's attachment row wraps (`CUI_NF_ROW_WRAP`; it had the text flag `CUI_NF_WRAP`, so it never broke) (fix) | eight pictures pasted in a narrow window: the chips were squeezed to "图..." and the last went past the composer's edge |
| `cui_app_last_present` (when the last frame was handed to the display) | the remote desktop spike (`spike/desk`, branch `ycode/desk-p0`): a video frame's latency up to its present |
| the Metal renderer: an image update waits only for the frame that last sampled that texture, not for the last frame (fix) | the remote desktop spike: a video's next texture (of three in turn) is written at once; `cui_image_update` p95 3.6 → 1.5 ms at 1080p |
| `cui_image_wrap` (a texture over an image the system holds: macOS a CVPixelBufferRef over an IOSurface, Windows D3D12 a shareable D3D11 texture's NT handle, no copy; `cui_renderer_iface.texture_wrap`) | YRemote's viewer: a decoded video frame shown without converting it to RGBA or uploading 8 MB |
| `cui_app_set_low_latency`, `cui_gpu_set_vsync` (frames presented as soon as drawn, two drawables in line on Metal; D3D12 and Vulkan not yet) | YRemote's viewer: the P0 spike measured 42 -> 20 ms from capture to screen without vsync |
| `cui_app_toggle_fullscreen`, `cui_app_is_fullscreen` (over upstream's `cui_app_fullscreen` and `cui_app_restore` since the 2026-12-28 merge) | YRemote's control center: the remote screen full screen (its plan 11 T3) |
| low latency: three drawables on Metal (two made `nextDrawable` wait 14-21 ms for the compositor every frame), and another thread's wake starts the frame at once (it waited for the clock: 8 ms on average); D3D12's `cui_gpu_set_vsync` (it was a no-op) | YRemote's viewer (its plan 09 S1): a decoded picture handed to the display p50 26 -> 0.5 ms (2026-12-22) |
| `cui_app_set_key_hook` (every key before CUI: the system's key code, down, mods; a modifier key on its own; taken keys never reach CUI. macOS; Windows with the scan code, 2026-12-19) | YRemote's remote screen: keys sent on to the other computer as they are, shortcuts included |
| `cui_png_encode` (`cui_write_png`'s picture as bytes; any thread) | YRemote's screenshots of the remote screen (its plan 13 T6): written with a UTF-8 path, off the UI thread |
| the caret stands still in a window without the focus: no frame for its blink (fix) | a window left behind another drew two frames a second for the composer's caret with nothing going on (plan 20 SC18) |
| `cui_window_visible`, `cui_input_visible` (macOS the occlusion state; Windows, SDL2, GLFW minimized or hidden; X11 also covered without a compositor) | the running animations go on in a window beside the one in use, and stop when nobody can see them (they stopped with the focus: plan 20 SC18) |
| `cui_markdown` splits its text into lines with `memchr` (fix) | an answer with a code block of thousands of lines was gone through byte by byte each frame near the view (plan 20 SC22) |
| lines break between Chinese, Japanese and Korean characters in markdown (`cui__cjk_break`, shared with plain text, which now also keeps an opening bracket off a line's end); `**`, `~~` and bare URLs beside them (fix) | answers in Chinese: a line stopped after the first English word or code span, `**foo()**是` showed its marks, a URL took the sentence after it |
| `cui_markdown_opts.code_link` / `cui_markdown_result.link_code` | the file paths agents write as inline code open the file |
| reference links, footnotes, alerts, entities, `<mail>` in markdown; `.definitions`, `.inline_html`, `.tasks_read_only`; `cui_strings.alert`; `cui_table_opts.header` (links and code in a table's header), `\|` in cells (fix) | answers and the Markdown preview showed them as written; the preview draws a document a section at a time, so each section is given all definitions |
| `cui_markdown_opts.edit` with `cui_markdown_hit` / `caret` / `row` / `row_edge` / `stop` (`cui_markdown_edit.c`); `cui_selectable_opts.pointer`; `cui_id_scope_now` / `cui_push_id_scope` | the Markdown preview edited as it looks (plan 24): the document is the editor's, the preview draws its caret and asks where a click or an arrow goes |
| `cui_markdown_block_at` | the Markdown preview's own buttons: a table's "+" bars and its row and column handles, a code block's language |
| `cui_table_opts.grid`, `cui_markdown_opts.table_grid` | the Markdown preview: columns told apart while cells are empty |
| `cui_app_clipboard_html` (macOS, Windows, X11) | what is pasted from a browser into the Markdown preview becomes Markdown (plan 24 step 4) |
| `cui_theme.over` / `.field` / `.shadow_dialog`, `cui_menu_look.check` / `.quiet`, `cui_key_take`, `cui_modal_opts.height` < 0, a bare modal as fast as a dialog | menus, dropdowns, tooltips, dialogs and the settings window in one look (docs/design/ui/surfaces.md): a clear line round every panel, fields of one kind; kit_dialog draws its own card |
| `cui_md_block_kind` has a tag, `tools/test_export_api.py` reads constants in parentheses, negative or with a comment after them; the Markdown list markers are not zeroed twice (GCC 15 saw a `memset` of NULL in the single-file build: `cui__frame_alloc` zeroes already) (fix) | CUI's own CI was red: the API export's check and "Single-file distribution (gcc)" |
