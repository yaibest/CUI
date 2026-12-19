# Building an app

[Getting started](getting-started.md) opens a window and the [tutorial](tutorial.md) builds a small app. This page covers what comes next: the window, when frames happen, what components hand back, work on other threads, and shipping. [Recipes](recipes.md) has complete programs for the common cases.

## Two ways to run

The callback form creates the window, calls your function for every frame and cleans up. Use it unless you need the loop yourself.

```c
static void frame(cui_ctx *ui, void *user) { /* components */ }

int main(void) {
    return cui_app_run(&(cui_app_desc){ .title = "Notes", .width = 900, .height = 600 }, frame, NULL);
}
```

The loop form gives you the loop, for a program that has its own work to do between frames:

```c
cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Notes" });
if (!app) return 1;
while (cui_app_frame(app)) {
    cui_ctx *ui = cui_app_ui(app);
    /* components */
}
cui_app_destroy(app);
```

`cui_app_frame` shows the previous frame, waits until there is something to do, and starts the next one. It returns false once the window is closed, or on macOS when the app is quit from its menu, with Cmd-Q, from the Dock or by AppleScript, so the code after the loop always runs. The callback form also gives smooth live resizing on Windows and macOS: the content keeps redrawing while the user drags the window's edge.

`cui_app_desc` sets up the window. Every field is optional:

| Field | Meaning |
|---|---|
| `title` | The window's title. Default "CUI". |
| `width`, `height` | The size in points, default 1080 by 720. A point is one pixel at 100% scale and two on a 2x display. |
| `min_width`, `min_height` | The smallest size the user can resize to, default 360 by 280. |
| `fixed_size` | The window cannot be resized. |
| `continuous` | Draw every frame even when nothing changes, for games and video. |
| `fixed_dt` | Recording a video: every frame advances `cui_time` by exactly this many seconds, and frames come at that rate, so a captured sequence plays animations at their true speed. 0 (the default) uses the clock. |
| `no_vsync` | With OpenGL, do not wait for the display. Frames are still capped at 120 Hz or the refresh rate. |
| `hidden` | Create the window without showing it, for tests. On macOS the app also stays out of the Dock and the app switcher and never takes the focus. Frames still render, so `cui_app_screenshot` works. |
| `renderer` | `CUI_RENDERER_AUTO` (default), `CUI_RENDERER_OPENGL`, `CUI_RENDERER_SOFTWARE` or `CUI_RENDERER_GPU` (Direct3D 12, Vulkan or Metal, in builds that have it; OpenGL if it cannot start). |
| `theme`, `accent` | The theme and accent to start with. |
| `follow_system_theme` | Use the system's light or dark setting where the platform reports it. `cui_app_follow_system_theme` turns it on or off while the app runs. |
| `app_id` | Linux: the name of the app's `.desktop` file without ".desktop", such as "org.example.Notes", so the desktop shows the app's name and icon for the window. See [Your app's name and icon on Linux](getting-started.md#your-apps-name-and-icon-on-linux). |
| `placement` | Where to open: a placement saved with `cui_app_placement`, so the window reopens with the size, place and maximized state it had. See [Reopen where it was](#reopen-where-it-was). |

## The window

```c
cui_app_set_title(NULL, "Notes: release plan");
cui_app_set_size(NULL, 1200, 800);
cui_vec2 size = cui_app_size(NULL);      /* in points */
if (cui_button(ui, "Quit")) cui_app_quit(NULL);
```

`NULL` means the app that is running, which is how a `cui_app_run` callback reaches its window. With the loop form you can pass your `cui_app *` instead. `cui_app_quit` ends the loop after the current frame.

`cui_app_maximize` maximizes the window, as its maximize button does. To open maximized, call it right after `cui_app_create`, or once on the first frame of a `cui_app_run` callback. It does nothing for a `fixed_size` window, or on Linux under a window manager that does not support it.

```c
static bool started;
if (!started) { cui_app_maximize(NULL); started = true; }
```

`cui_app_minimize` minimizes the window and `cui_app_restore` undoes a maximize or a minimize: a minimized window comes back as it was, maximized or not. `cui_app_window_state` says whether the window is normal, maximized or minimized, and `cui_app_set_position` moves it. On Linux the window manager carries these out in its own time, so a change can take a few frames to show, and a window manager without the support ignores it. `cui_app_hide` takes the window off the screen and out of the taskbar while `cui_app_frame` goes on, for an app that stays in a tray icon when its window is closed; `cui_app_activate` brings it back (on macOS a click on the Dock icon does too).

```c
if (cui_button(ui, "Minimize")) cui_app_minimize(NULL);
if (cui_app_window_state(NULL) == CUI_WINDOW_MAXIMIZED && cui_button(ui, "Restore")) cui_app_restore(NULL);
```

`cui_app_set_zoom` makes the whole interface larger or smaller, like a browser's zoom: at 1.2 the window holds 1.2 times fewer points and each point is 1.2 times more pixels, so text and icons are drawn sharp at the new size rather than stretched. Pointer and drop positions are converted for you. The window's minimum size is `min_width` and `min_height` zoomed, and a window smaller than that grows to it; on macOS the window buttons sit in the zoomed `titlebar_height`. The new zoom is used from the next frame. Without a `cui_app`, call `cui_set_zoom` and keep passing the window's own points to `cui_set_viewport`.

```c
if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_EQUAL)) cui_app_set_zoom(NULL, cui_zoom(ui) + 0.1f);
if (cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_MINUS)) cui_app_set_zoom(NULL, cui_zoom(ui) - 0.1f);
```

### Reopen where it was

Save `cui_app_placement` before the window closes and hand it back as `cui_app_desc.placement`. The window then opens with the size and place it had, and maximized if it was:

```c
/* when the app closes, before cui_app_destroy: keep this in the app's settings */
cui_window_placement saved;
cui_app_placement(app, &saved);

/* when it starts again */
cui_app *next = cui_app_create(&(cui_app_desc){ .title = "Notes", .placement = &saved });
```

A placement holds the size and place the window has when it is neither maximized nor minimized, and whether it is maximized, so a window closed maximized reopens maximized and restores to its normal size. For a minimized window it holds the state the window comes back in: one closed from the taskbar reopens maximized if it was minimized from maximized. The size is in points; the position is the top-left corner of the window's content in desktop coordinates (pixels on Windows and X11, points on macOS), only to be passed back. A place on a monitor that is no longer there is left to the system. Wayland lets a window neither read nor choose its place: there `has_position` is false and the compositor places the window.

An app that draws its own title bar (tabs in it, say) sets `custom_titlebar`. On macOS the content then reaches the window's top edge under a transparent title bar with no title; the window buttons stay, centered in the top `titlebar_height` points with the close button's left edge at `titlebar_buttons_left`. Start a window drag from a left press in your bar with `cui_app_drag_window(NULL)` and call `cui_app_titlebar_double_click(NULL)` on a double click there; `cui_app_titlebar_buttons_end(NULL)` says where the buttons end so the bar can start after them (0 in full screen). Other platforms keep the system title bar for now.

```c
cui_app *app = cui_app_create(&(cui_app_desc){ .title = "Editor", .custom_titlebar = true,
                                               .titlebar_height = 52, .titlebar_buttons_left = 20 });
```

`cui_app_native_window` returns the system's handle (an `HWND`, an `NSWindow *`, an X11 `Window`, an `SDL_Window *` or a `GLFWwindow *`) for the things CUI does not wrap, such as a window icon or a system tray entry. `cui_app_backend` names the backend in use.

File dialogs, opening links and screenshots are in [Getting started](getting-started.md#7-files-and-links).

## When frames happen

A CUI app is event driven. A frame is drawn when there is input, while something animates, and when a component needs one (a blinking caret, a tooltip's delay, a toast about to leave). Otherwise the app sleeps and uses no CPU.

This means your frame function is not called on a clock. If something of yours changes with time, say so:

```c
cui_request_wakeup(ui, 1.0f);    /* a frame within a second, even with no input */
```

Call it every frame for as long as you need it. Use it for a clock, a countdown, or data you poll. `cui_request_redraw(ui)` asks for one more frame right away, and `.continuous = true` in `cui_app_desc` draws every frame. `cui_time(ui)` is the app's clock in seconds, and `cui_delta_time(ui)` the time since the last frame.

Do not do slow work in the frame function. Reading a large file or waiting on the network there freezes the window, because nothing is drawn until the function returns.

## Other threads

A `cui_ctx` is used from one thread. Run long work on another thread, share plain data with it (an atomic, or a struct behind a mutex), and read that data in the frame function. The worker never calls CUI. While it runs, call `cui_request_wakeup` each frame so the interface keeps up. [Recipes](recipes.md#a-long-task-on-another-thread) has the whole program.

## What components hand back

Every component returns what happened in this frame. The forms repeat across the library:

| Returns | Meaning | Examples |
|---|---|---|
| `bool` | true on the frame it is clicked, or on the frame it changes the value you passed | `cui_button`, `cui_checkbox`, `cui_select`, `cui_slider` |
| `int` index | the item chosen this frame, or -1 | `cui_breadcrumb`, `cui_command_palette`, `cui_reactions` |
| `int` flags | several things at once, tested with `&` | `cui_input`: `CUI_CHANGED`, `CUI_SUBMITTED`, `CUI_FOCUSED`, `CUI_BLURRED` |
| a result struct | the larger components, with one field per event | `cui_markdown`, `cui_code_editor`, `cui_trace_view` |

A value you pass by pointer (`bool *`, `int *`, `float *`, a text buffer) is yours. The component reads it to draw and writes it when the user changes it, so the same variable can be changed by your own code at any time. Each component's page lists what it returns and the fields of its result.

## Turning parts of the screen off

Everything inside a disabled scope is greyed out and takes no input:

```c
cui_disabled_scope(ui, !signed_in) {
    cui_input(ui, "comment", comment, sizeof comment, .placeholder = "Add a comment");
    cui_button(ui, "Post");
}
```

Most components also take `.disabled = true` for one control.

## Your own shortcuts and input

Ask for a shortcut in the frame function, and skip it while the user is typing:

```c
if (!cui_wants_keyboard(ui) && cui_shortcut(ui, CUI_MOD_PRIMARY, CUI_KEY_S)) save();
```

`CUI_MOD_PRIMARY` is Command on macOS and Ctrl elsewhere. `cui_key_pressed`, `cui_key_down`, `cui_mouse_pos`, `cui_mouse_down` and `cui_mouse_clicked` read the raw state, and `cui_wants_mouse` is true while the pointer is over a component or held by one. Files dropped on the window arrive through `cui_dropped_file_count` and `cui_dropped_file`; `cui_file_drag_pos` says where they are dragged (while `cui_file_drag_active`) or were dropped, and a target of your own that takes them calls `cui_claim_dropped_files` so the rest of the frame sees none.

## Shipping

Build a release with `cui_app_target` in your CMake project (see [Getting started](getting-started.md#with-cmake-recommended)):

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=MinSizeRel
cmake --build build
```

The result is one executable. The library, the fonts and the icons are inside it, so there is nothing to install beside it.

- **Windows:** the app has no console window. Add an icon and version details with your own `.rc` file, as for any Windows program.
- **macOS:** the build gives a plain executable. To get an app with an icon in the Dock, set `MACOSX_BUNDLE` on your target and supply an `Info.plist`, as for any CMake app. An unsigned app is stopped by Gatekeeper on other people's machines until you sign and notarize it.
- **Linux:** the app needs `libX11` at run time, which desktop systems have (through XWayland on Wayland). OpenGL is loaded when it is present, and the software renderer is used when it is not, so the app also starts on a machine with no GPU driver.

CUI is MIT licensed. The fonts and icons inside your executable have their own licenses, which ask you to keep their notices: ship [THIRD_PARTY.md](../THIRD_PARTY.md) and the license files it names with your app, or build with your own fonts (`CUI_NO_DEFAULT_FONTS`, see [Getting started](getting-started.md#options)).
