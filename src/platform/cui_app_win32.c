/* Win32 backend (Windows 7 and later). Per-monitor DPI awareness, WGL
 * OpenGL 3.3 with a GDI software fallback, UTF-16 text input with the IME
 * placed at the caret, clipboard, dark title bars and smooth live resizing. */
#include "cui_platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <imm.h>

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif

typedef HGLRC (WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);
typedef BOOL (WINAPI *PFN_wglSwapIntervalEXT)(int);
typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef HRESULT (WINAPI *PFN_SetProcessDpiAwareness)(int);
typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
typedef BOOL (WINAPI *PFN_AdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
typedef struct { int cxLeftWidth, cxRightWidth, cyTopHeight, cyBottomHeight; } cui__win32_margins;
typedef HRESULT (WINAPI *PFN_DwmExtendFrameIntoClientArea)(HWND, const cui__win32_margins *);
typedef HANDLE (WINAPI *PFN_CreateWaitableTimerExW)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);

#define WGL_CONTEXT_MAJOR_VERSION_ARB_ 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB_ 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB_ 0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB_ 0x0001

typedef struct {
    HWND hwnd;
    HDC hdc;
    HGLRC glrc;
    int width, height;     /* client pixels */
    float scale;
    bool tracking;
    WCHAR high_surrogate;
    bool hook_ate_key;     /* the app's key hook took the last key down: its WM_CHAR is not text here */
    RECT ime_caret;        /* the focused text field's caret in client pixels, where the IME opens */
    bool ime_caret_set;
    int sys_caret_h;       /* height of our hidden system caret, 0 while there is none */
    HCURSOR cursors[CUI_CURSOR_COUNT];
    cui_cursor cursor;
    bool in_size_move;
    double transition_until;   /* a DWM maximize, minimize or restore animation runs until then */
    bool swap_fast, vsync;     /* the swap interval is 0 for that animation; vsync as the app asked */
    PFN_wglSwapIntervalEXT set_swap_interval;
    BITMAPINFO bmi;
    HANDLE timer;          /* timed waits: high resolution where Windows has it (10 1803 and later) */
    bool full;             /* cui_app_toggle_fullscreen: borderless over the monitor; the place and style before */
    WINDOWPLACEMENT full_place;
    LONG full_style;
} cui__win32;

static HMODULE cui__opengl32;
static PFN_GetDpiForWindow cui__GetDpiForWindow;
static PFN_AdjustWindowRectExForDpi cui__AdjustWindowRectExForDpi;

static cui__win32 *cui__w(cui_app *app) { return app->plat; }

double cui__plat_now(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

const char *cui__plat_name(void) { return "win32"; }

int cui__plat_system_dark(void) {
    HKEY key;
    DWORD value = 1, size = sizeof value;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return -1;
    LONG r = RegQueryValueExW(key, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&value, &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS) return -1;
    return value == 0 ? 1 : 0;
}

static void cui__win32_dpi_awareness(void) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    PFN_SetProcessDpiAwarenessContext ctx = user32 ? (PFN_SetProcessDpiAwarenessContext)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
    if (user32) {
        cui__GetDpiForWindow = (PFN_GetDpiForWindow)(void *)GetProcAddress(user32, "GetDpiForWindow");
        cui__AdjustWindowRectExForDpi = (PFN_AdjustWindowRectExForDpi)(void *)GetProcAddress(user32, "AdjustWindowRectExForDpi");
    }
    if (ctx && ctx((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */)) return;
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        PFN_SetProcessDpiAwareness f = (PFN_SetProcessDpiAwareness)(void *)GetProcAddress(shcore, "SetProcessDpiAwareness");
        if (f && SUCCEEDED(f(2))) return;
    }
    SetProcessDPIAware();
}

static float cui__win32_window_scale(HWND hwnd) {
    const char *env = getenv("CUI_SCALE");
    if (env) { float s = (float)atof(env); if (s > 0.25f && s < 8) return s; }
    UINT dpi = 96;
    if (cui__GetDpiForWindow && hwnd) dpi = cui__GetDpiForWindow(hwnd);
    else {
        HDC dc = GetDC(NULL);
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(NULL, dc);
    }
    return dpi > 0 ? (float)dpi / 96.0f : 1.0f;
}

static void cui__win32_dark_titlebar(HWND hwnd, bool dark) {
    static PFN_DwmSetWindowAttribute set;
    static bool tried;
    if (!tried) {
        tried = true;
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) set = (PFN_DwmSetWindowAttribute)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    }
    if (!set) return;
    BOOL v = dark ? TRUE : FALSE;
    if (FAILED(set(hwnd, 20, &v, sizeof v))) set(hwnd, 19, &v, sizeof v);
}

/* Keeps DWM's drop shadow and Windows 11 rounded corners when WM_NCCALCSIZE removes the system title bar. */
static void cui__win32_custom_frame(HWND hwnd) {
    static PFN_DwmExtendFrameIntoClientArea extend;
    static PFN_DwmSetWindowAttribute set;
    static bool tried;
    if (!tried) {
        tried = true;
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) {
            extend = (PFN_DwmExtendFrameIntoClientArea)(void *)GetProcAddress(dwm, "DwmExtendFrameIntoClientArea");
            set = (PFN_DwmSetWindowAttribute)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
        }
    }
    if (extend) {
        cui__win32_margins m = { 0, 0, 1, 0 };
        extend(hwnd, &m);
    }
    if (set) {
        DWORD pref = 2;   /* DWMWCP_ROUND (Windows 11; ignored on Windows 10) */
        set(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof pref);
    }
}

/* The frame around the content at the window's DPI; left and top are negative (top is 0 for custom_titlebar). */
static RECT cui__win32_frame(HWND hwnd, bool custom_titlebar) {
    RECT r = { 0, 0, 0, 0 };
    DWORD style = (DWORD)GetWindowLongW(hwnd, GWL_STYLE);
    if (cui__AdjustWindowRectExForDpi && cui__GetDpiForWindow) cui__AdjustWindowRectExForDpi(&r, style, FALSE, 0, cui__GetDpiForWindow(hwnd));
    else AdjustWindowRectEx(&r, style, FALSE, 0);
    if (custom_titlebar) r.top = 0;
    return r;
}

static int cui__win32_mods(void) {
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= CUI_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= CUI_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= CUI_MOD_ALT;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= CUI_MOD_SUPER;
    return m;
}

static cui_key cui__win32_key(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return (cui_key)(CUI_KEY_A + (int)(vk - 'A'));
    if (vk >= '0' && vk <= '9') return (cui_key)(CUI_KEY_0 + (int)(vk - '0'));
    if (vk >= VK_F1 && vk <= VK_F12) return (cui_key)(CUI_KEY_F1 + (int)(vk - VK_F1));
    switch (vk) {
    case VK_TAB: return CUI_KEY_TAB;
    case VK_RETURN: return CUI_KEY_ENTER;
    case VK_ESCAPE: return CUI_KEY_ESCAPE;
    case VK_BACK: return CUI_KEY_BACKSPACE;
    case VK_DELETE: return CUI_KEY_DELETE;
    case VK_SPACE: return CUI_KEY_SPACE;
    case VK_LEFT: return CUI_KEY_LEFT;
    case VK_RIGHT: return CUI_KEY_RIGHT;
    case VK_UP: return CUI_KEY_UP;
    case VK_DOWN: return CUI_KEY_DOWN;
    case VK_HOME: return CUI_KEY_HOME;
    case VK_END: return CUI_KEY_END;
    case VK_PRIOR: return CUI_KEY_PAGE_UP;
    case VK_NEXT: return CUI_KEY_PAGE_DOWN;
    case VK_OEM_MINUS: return CUI_KEY_MINUS;
    case VK_OEM_PLUS: return CUI_KEY_EQUAL;
    case VK_OEM_COMMA: return CUI_KEY_COMMA;
    case VK_OEM_PERIOD: return CUI_KEY_PERIOD;
    case VK_OEM_2: return CUI_KEY_SLASH;
    case VK_OEM_4: return CUI_KEY_LEFT_BRACKET;
    case VK_OEM_6: return CUI_KEY_RIGHT_BRACKET;
    case VK_OEM_5: return CUI_KEY_BACKSLASH;
    default: return CUI_KEY_NONE;
    }
}

static void cui__win32_set_cursor(void *user, cui_cursor c) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    if ((int)c < 0 || c >= CUI_CURSOR_COUNT) return;
    w->cursor = c;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(w->hwnd, &p);
    if (p.x >= 0 && p.y >= 0 && p.x < w->width && p.y < w->height) SetCursor(w->cursors[c]);
}

static void cui__win32_set_clip(void *user, const char *utf8) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0 || !OpenClipboard(w->hwnd)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)n * sizeof(WCHAR));
    if (mem) {
        WCHAR *dst = GlobalLock(mem);
        MultiByteToWideChar(CP_UTF8, 0, utf8, -1, dst, n);
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    }
    CloseClipboard();
}

static const char *cui__win32_get_clip(void *user) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    if (!OpenClipboard(w->hwnd)) return NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const char *result = NULL;
    if (h) {
        const WCHAR *src = GlobalLock(h);
        if (src) {
            int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, NULL, 0, NULL, NULL);
            if (n > 0) {
                char *buf = malloc((size_t)n);
                if (buf) {
                    WideCharToMultiByte(CP_UTF8, 0, src, -1, buf, n, NULL, NULL);
                    /* drop carriage returns */
                    char *o = buf;
                    for (char *p = buf; *p; p++) if (*p != '\r') *o++ = *p;
                    *o = 0;
                    cui__app_set_clipboard_cache(app, buf);
                    free(buf);
                    result = app->clipboard;
                }
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return result;
}

/* Tells the input method where the caret is: the composition window starts at
 * the caret and the candidate list opens under the line without covering it.
 * IMEs differ in what they read, so each form is set. Chinese IMEs running
 * through TSF take the candidate position, Japanese and Korean IMEs the
 * excluded rectangle, and older IMEs, magnifiers and screen readers follow the
 * system caret, which stays hidden: CUI draws its own. */
static void cui__win32_place_ime(cui__win32 *w) {
    if (!w->ime_caret_set) return;
    RECT c = w->ime_caret;
    if (GetFocus() == w->hwnd) {
        int h = (int)(c.bottom - c.top);
        if (w->sys_caret_h != h) {
            if (w->sys_caret_h) DestroyCaret();
            w->sys_caret_h = CreateCaret(w->hwnd, NULL, 1, h) ? h : 0;
        }
        if (w->sys_caret_h) SetCaretPos(c.left, c.top);
    }
    HIMC imc = ImmGetContext(w->hwnd);
    if (!imc) return;   /* no IME for this window or this keyboard layout */
    COMPOSITIONFORM comp;
    memset(&comp, 0, sizeof comp);
    comp.dwStyle = CFS_POINT;
    comp.ptCurrentPos.x = c.left;
    comp.ptCurrentPos.y = c.top;
    ImmSetCompositionWindow(imc, &comp);
    CANDIDATEFORM cand;
    memset(&cand, 0, sizeof cand);
    cand.dwIndex = 0;
    cand.dwStyle = CFS_CANDIDATEPOS;
    cand.ptCurrentPos.x = c.left;
    cand.ptCurrentPos.y = c.bottom;
    ImmSetCandidateWindow(imc, &cand);
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos.y = c.top;
    cand.rcArea = c;
    ImmSetCandidateWindow(imc, &cand);
    ImmReleaseContext(w->hwnd, imc);
}

/* CUI calls this every frame a text field has focus, with the caret in window
 * points; the IME is told only when the caret moved. */
static void cui__win32_text_input_rect(void *user, cui_rect caret) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    float s = w->scale;
    RECT r;
    r.left = (LONG)floorf(caret.x * s);
    r.top = (LONG)floorf(caret.y * s);
    r.right = r.left + CUI_MAX(1, (LONG)ceilf(caret.w * s));
    r.bottom = r.top + CUI_MAX(1, (LONG)ceilf(caret.h * s));
    if (w->ime_caret_set && EqualRect(&r, &w->ime_caret)) return;
    w->ime_caret = r;
    w->ime_caret_set = true;
    cui__win32_place_ime(w);
}

/* Maximize, minimize and restore play a DWM animation that holds the swap chain: a vsync swap
 * inside it blocks the message loop for the whole animation, about a second. Present without
 * vsync while it runs, so frames keep coming and DWM animates the latest one; the first swap
 * after it puts vsync back (cui__plat_gl_swap). Reported in issue 117. */
static void cui__win32_transition(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->vsync || !w->set_swap_interval) return;
    w->transition_until = cui__plat_now() + 0.32;
    if (!w->swap_fast) { w->set_swap_interval(0); w->swap_fast = true; app->present_fast = true; }
}

static LRESULT CALLBACK cui__win32_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    cui_app *app = (cui_app *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!app) {
        if (msg == WM_NCCREATE) {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    cui__win32 *w = cui__w(app);
    cui_ctx *ui = app->ui;
    float s = w ? w->scale : 1.0f;
    switch (msg) {
    case WM_NCCALCSIZE:
        if (app->desc.custom_titlebar && wp) {
            NCCALCSIZE_PARAMS *nc = (NCCALCSIZE_PARAMS *)lp;
            RECT *r = &nc->rgrc[0];
            RECT f = cui__win32_frame(hwnd, true);
            /* Keep Windows' native invisible resize border on left, right and bottom, and remove the top
             * caption so content reaches y = 0. When maximized, inset the top by the frame overhang too
             * so the top bar stays inside the monitor work area. */
            r->left -= f.left;
            r->right -= f.right;
            r->bottom -= f.bottom;
            if (IsZoomed(hwnd)) r->top += f.bottom;
            return 0;
        }
        break;
    case WM_NCHITTEST:
        if (app->desc.custom_titlebar && w) {
            LRESULT hit = DefWindowProcW(hwnd, msg, wp, lp);
            if (hit != HTCLIENT) return hit;
            if (!IsZoomed(hwnd) && !app->desc.fixed_size) {
                POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                ScreenToClient(hwnd, &pt);
                int top_h = (int)(5.0f * s + 0.5f);
                int corner_w = (int)(10.0f * s + 0.5f);
                if (pt.y >= 0 && pt.y < top_h) {
                    if (pt.x < corner_w) return HTTOPLEFT;
                    if (pt.x >= w->width - corner_w) return HTTOPRIGHT;
                    return HTTOP;
                }
            }
            return HTCLIENT;
        }
        break;
    case WM_CLOSE:
        app->running = false;
        return 0;
    case WM_SIZE:
        if (w) {
            w->width = LOWORD(lp);
            w->height = HIWORD(lp);
            if (wp == SIZE_MINIMIZED) cui_input_visible(ui, false);
            else if (IsWindowVisible(hwnd)) cui_input_visible(ui, true);
            cui_request_redraw(ui);
            if (w->in_size_move && w->width > 0 && w->height > 0) cui__app_live_frame(app);
        }
        return 0;
    case WM_SHOWWINDOW: cui_input_visible(ui, wp && !IsIconic(hwnd)); break;   /* (covered by other windows: Windows does not tell) */
    case WM_ENTERSIZEMOVE: if (w) w->in_size_move = true; return 0;
    case WM_SYSCOMMAND: {   /* the title bar's buttons and double-click, the taskbar */
        UINT cmd = (UINT)wp & 0xFFF0;
        if (cmd == SC_MAXIMIZE || cmd == SC_MINIMIZE || cmd == SC_RESTORE) cui__win32_transition(app);
        break;   /* DefWindowProc runs the command */
    }
    case WM_EXITSIZEMOVE: if (w) w->in_size_move = false; return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        if (w && w->in_size_move) cui__app_live_frame(app);
        cui_request_redraw(ui);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DPICHANGED: {
        if (w) w->scale = (float)HIWORD(wp) / 96.0f;
        RECT *r = (RECT *)lp;
        SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        cui_request_redraw(ui);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        float sc = w ? w->scale : cui__win32_window_scale(hwnd);
        RECT f = cui__win32_frame(hwnd, app->desc.custom_titlebar);
        sc *= cui_zoom(app->ui);   /* the minimum is in the app's points, zoomed */
        mm->ptMinTrackSize.x = (LONG)(app->desc.min_width * sc) + (f.right - f.left);
        mm->ptMinTrackSize.y = (LONG)(app->desc.min_height * sc) + (f.bottom - f.top);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (w && !w->tracking) {
            TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            w->tracking = true;
        }
        cui_input_mouse_move(ui, (float)GET_X_LPARAM(lp) / s, (float)GET_Y_LPARAM(lp) / s);
        return 0;
    case WM_MOUSELEAVE:
        if (w) w->tracking = false;
        cui_input_mouse_leave(ui);
        return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
        cui_mouse_button b = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? CUI_MOUSE_LEFT
                           : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? CUI_MOUSE_RIGHT : CUI_MOUSE_MIDDLE;
        cui_input_mouse_move(ui, (float)GET_X_LPARAM(lp) / s, (float)GET_Y_LPARAM(lp) / s);
        cui_input_mouse_button(ui, b, down);
        if (down) SetCapture(hwnd);
        else if (!(wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) ReleaseCapture();
        return 0;
    }
    case WM_MOUSEWHEEL:
        cui_input_scroll(ui, 0, (float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA);
        return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        if (n > 64) n = 64;
        POINT pt = { 0, 0 };
        DragQueryPoint(drop, &pt);
        char *paths[64] = { 0 };   /* zeroed: MinGW cannot tell that only the first `got` are read */
        int got = 0;
        for (UINT i = 0; i < n; i++) {
            UINT len = DragQueryFileW(drop, i, NULL, 0);
            WCHAR *wbuf = (WCHAR *)malloc(sizeof(WCHAR) * (len + 1));
            if (!wbuf) continue;
            DragQueryFileW(drop, i, wbuf, len + 1);
            int u = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, NULL, 0, NULL, NULL);
            char *ubuf = u > 0 ? (char *)malloc((size_t)u) : NULL;
            if (ubuf) { WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, ubuf, u, NULL, NULL); paths[got++] = ubuf; }
            free(wbuf);
        }
        DragFinish(drop);
        cui_input_file_drop(ui, (const char *const *)paths, got, (float)pt.x / s, (float)pt.y / s);
        for (int i = 0; i < got; i++) free(paths[i]);
        SetForegroundWindow(hwnd);
        return 0;
    }
    case WM_MOUSEHWHEEL:
        cui_input_scroll(ui, -(float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA, 0);
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        if (app->key_hook) {   /* (cui_app_set_key_hook: the scan code, 0xE0xx for an extended key) */
            int sc = (int)((lp >> 16) & 0xff);
            if (lp & (1 << 24)) sc |= 0xE000;
            if (!(sc & 0xff)) sc = (int)MapVirtualKeyW((UINT)wp, MAPVK_VK_TO_VSC_EX);
            if (sc && app->key_hook(app->key_hook_user, sc, down, cui__win32_mods())) {
                if (w) w->hook_ate_key = down;
                return 0;
            }
            if (w) w->hook_ate_key = false;
        }
        cui_key k = cui__win32_key(wp);
        if (k) cui_input_key(ui, k, down, cui__win32_mods());
        else if (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU || wp == VK_LWIN || wp == VK_RWIN)
            cui_input_key(ui, CUI_KEY_NONE, down, cui__win32_mods());   /* a modifier on its own: releasing Ctrl after a shortcut must register */
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;
        if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) return 0;
        return 0;
    }
    case WM_CHAR: {
        WCHAR c = (WCHAR)wp;
        if (w && w->hook_ate_key) return 0;   /* (its key went to the app's hook) */
        if (c >= 0xD800 && c <= 0xDBFF) { if (w) w->high_surrogate = c; return 0; }
        uint32_t cp = c;
        if (c >= 0xDC00 && c <= 0xDFFF) {
            if (!w || !w->high_surrogate) return 0;
            cp = 0x10000 + (((uint32_t)w->high_surrogate - 0xD800) << 10) + ((uint32_t)c - 0xDC00);
            w->high_surrogate = 0;
        }
        if (cp < 32 || cp == 127) return 0;
        char buf[8];
        int n = cui__utf8_encode(cp, buf);
        buf[n] = 0;
        cui_input_text(ui, buf);
        return 0;
    }
    /* Text committed in an IME arrives as WM_CHAR, one UTF-16 unit at a time:
     * DefWindowProcW turns the result string of WM_IME_COMPOSITION into
     * WM_IME_CHAR and those into WM_CHAR, so neither is read here. The text
     * being composed is drawn by the focused field (cui_input_preedit), so
     * the system's own composition window stays hidden. */
    case WM_IME_SETCONTEXT:
        lp &= ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW;
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_IME_STARTCOMPOSITION:
        if (w) cui__win32_place_ime(w);
        return 0;   /* no system composition window */
    case WM_IME_COMPOSITION:
        if (lp & GCS_COMPSTR) {
            HIMC imc = ImmGetContext(hwnd);
            if (imc) {
                LONG bytes = ImmGetCompositionStringW(imc, GCS_COMPSTR, NULL, 0);
                WCHAR wbuf[256];
                if (bytes < 0) bytes = 0;
                if (bytes > (LONG)sizeof wbuf - 2) bytes = (LONG)sizeof wbuf - 2;
                ImmGetCompositionStringW(imc, GCS_COMPSTR, wbuf, (DWORD)bytes);
                int wn = (int)(bytes / 2);
                wbuf[wn] = 0;
                LONG caret16 = ImmGetCompositionStringW(imc, GCS_CURSORPOS, NULL, 0);
                char utf8[768];
                int n = WideCharToMultiByte(CP_UTF8, 0, wbuf, wn, utf8, (int)sizeof utf8 - 1, NULL, NULL);
                utf8[n < 0 ? 0 : n] = 0;
                int caret = caret16 >= 0 && caret16 <= wn ? WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)caret16, NULL, 0, NULL, NULL) : -1;
                cui_input_preedit(ui, utf8, caret);
                ImmReleaseContext(hwnd, imc);
            }
        }
        break;   /* DefWindowProcW still turns the result string into WM_CHAR */
    case WM_IME_ENDCOMPOSITION:
        cui_input_preedit(ui, NULL, 0);
        break;
    case WM_SETFOCUS:
        if (w) cui__win32_place_ime(w);
        cui_input_focus(ui, true);
        return 0;
    case WM_KILLFOCUS:
        if (w && w->sys_caret_h) { DestroyCaret(); w->sys_caret_h = 0; }
        cui_input_focus(ui, false);
        return 0;
    case WM_SETCURSOR:
        if (w && LOWORD(lp) == HTCLIENT) { SetCursor(w->cursors[w->cursor]); return TRUE; }
        break;
    case WM_SETTINGCHANGE:
        if (app->desc.follow_system_theme && lp && lstrcmpW((LPCWSTR)lp, L"ImmersiveColorSet") == 0) {
            int dark = cui__plat_system_dark();
            if (dark >= 0) {
                cui_set_theme(ui, dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
                cui__win32_dark_titlebar(hwnd, dark == 1);
            }
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool cui__plat_init(cui_app *app) {
    cui__win32_dpi_awareness();
    cui__win32 *w = calloc(1, sizeof *w);
    if (!w) return false;
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = cui__win32_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.lpszClassName = L"CUIWindow";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPEDWINDOW;
    if (app->desc.fixed_size) style &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    float scale = cui__win32_window_scale(NULL);
    RECT r = { 0, 0, (LONG)(app->desc.width * scale), (LONG)(app->desc.height * scale) };
    AdjustWindowRectEx(&r, style, FALSE, 0);
    if (app->desc.custom_titlebar) r.top = 0;
    WCHAR title[256];
    MultiByteToWideChar(CP_UTF8, 0, app->title, -1, title, 256);
    app->plat = w;
    const cui_window_placement *pl = app->desc.placement;
    int left = CW_USEDEFAULT, top = CW_USEDEFAULT;
    if (pl && pl->has_position) {
        /* only a place whose title bar is on a monitor: one that was unplugged leaves it to Windows */
        LONG cap_h = app->desc.custom_titlebar ? (LONG)(32.0f * scale) : -r.top;
        RECT caption = { pl->x + r.left, pl->y + r.top, pl->x + r.right, pl->y + r.top + cap_h };
        if (MonitorFromRect(&caption, MONITOR_DEFAULTTONULL)) { left = caption.left; top = caption.top; }
    }
    w->hwnd = CreateWindowExW(0, wc.lpszClassName, title, style, left, top, r.right - r.left, r.bottom - r.top,
                              NULL, NULL, inst, app);
    if (!w->hwnd) { free(w); app->plat = NULL; return false; }
    if (app->desc.custom_titlebar) {
        cui__win32_custom_frame(w->hwnd);
        SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    DragAcceptFiles(w->hwnd, TRUE);   /* files dropped from Explorer arrive as WM_DROPFILES */
    w->scale = cui__win32_window_scale(w->hwnd);
    if (w->scale != scale) {
        /* the frame at the DPI of the monitor the window opened on, which a saved place can make
         * another than the primary one */
        RECT f = cui__win32_frame(w->hwnd, app->desc.custom_titlebar);
        int fw = (int)(app->desc.width * w->scale) + (f.right - f.left);
        int fh = (int)(app->desc.height * w->scale) + (f.bottom - f.top);
        SetWindowPos(w->hwnd, NULL, 0, 0, fw, fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    /* the frame was measured at the primary monitor's DPI: place the content exactly */
    if (left != CW_USEDEFAULT) cui__plat_set_position(app, pl->x, pl->y);
    RECT cr;
    GetClientRect(w->hwnd, &cr);
    w->width = cr.right; w->height = cr.bottom;
    w->hdc = GetDC(w->hwnd);
    LPCWSTR ids[CUI_CURSOR_COUNT] = { (LPCWSTR)IDC_ARROW, (LPCWSTR)IDC_HAND, (LPCWSTR)IDC_IBEAM, (LPCWSTR)IDC_SIZEWE,
                                      (LPCWSTR)IDC_SIZENS, (LPCWSTR)IDC_SIZEALL, (LPCWSTR)IDC_NO };
    for (int i = 0; i < CUI_CURSOR_COUNT; i++) w->cursors[i] = LoadCursorW(NULL, ids[i]);
    cui__win32_dark_titlebar(w->hwnd, app->desc.theme == CUI_THEME_DARK);
    cui_platform_iface pi;
    memset(&pi, 0, sizeof pi);
    pi.user = app;
    pi.set_clipboard = cui__win32_set_clip;
    pi.get_clipboard = cui__win32_get_clip;
    pi.set_cursor = cui__win32_set_cursor;
    pi.set_text_input_rect = cui__win32_text_input_rect;
    cui_set_platform(app->ui, &pi);
    return true;
}

void cui__plat_show(cui_app *app) {
    cui__win32 *w = cui__w(app);
    const cui_window_placement *pl = app->desc.placement;
    ShowWindow(w->hwnd, pl && pl->state == CUI_WINDOW_MAXIMIZED ? SW_SHOWMAXIMIZED : SW_SHOWDEFAULT);
    UpdateWindow(w->hwnd);
}

void cui__plat_shutdown(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w) return;
    if (w->glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(w->glrc); }
    if (w->hdc) ReleaseDC(w->hwnd, w->hdc);
    if (w->timer) CloseHandle(w->timer);
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);   /* no more messages to the app */
    DestroyWindow(w->hwnd);
    free(w);
    app->plat = NULL;
}

void *cui__plat_gl_proc(const char *name) {
    void *p = (void *)wglGetProcAddress(name);
    if (p == NULL || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1) {
        if (!cui__opengl32) cui__opengl32 = LoadLibraryW(L"opengl32.dll");
        p = cui__opengl32 ? (void *)GetProcAddress(cui__opengl32, name) : NULL;
    }
    return p;
}

bool cui__plat_gl_create(cui_app *app, bool vsync) {
    cui__win32 *w = cui__w(app);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(w->hdc, &pfd);
    if (!pf || !SetPixelFormat(w->hdc, pf, &pfd)) return false;
    HGLRC legacy = wglCreateContext(w->hdc);
    if (!legacy) return false;
    wglMakeCurrent(w->hdc, legacy);
    PFN_wglCreateContextAttribsARB create = (PFN_wglCreateContextAttribsARB)(void *)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!create) { wglMakeCurrent(NULL, NULL); wglDeleteContext(legacy); return false; }
    int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB_, 3, WGL_CONTEXT_MINOR_VERSION_ARB_, 3,
                    WGL_CONTEXT_PROFILE_MASK_ARB_, WGL_CONTEXT_CORE_PROFILE_BIT_ARB_, 0 };
    HGLRC ctx = create(w->hdc, NULL, attrs);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(legacy);
    if (!ctx) return false;
    if (!wglMakeCurrent(w->hdc, ctx)) { wglDeleteContext(ctx); return false; }
    w->glrc = ctx;
    PFN_wglSwapIntervalEXT swap = (PFN_wglSwapIntervalEXT)(void *)wglGetProcAddress("wglSwapIntervalEXT");
    if (swap) swap(vsync ? 1 : 0);
    w->set_swap_interval = swap;
    w->vsync = vsync;
    return true;
}

void cui__plat_gl_swap(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w->swap_fast && cui__plat_now() >= w->transition_until) {   /* the window animation is over */
        w->set_swap_interval(1);
        w->swap_fast = false;
        app->present_fast = false;
        cui_request_redraw(app->ui);
    }
    SwapBuffers(w->hdc);
}

void cui__plat_present(cui_app *app, const void *bgra, int width, int height, int stride) {
    cui__win32 *w = cui__w(app);
    BITMAPINFO *bmi = &w->bmi;
    memset(bmi, 0, sizeof *bmi);
    bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi->bmiHeader.biWidth = stride / 4;
    bmi->bmiHeader.biHeight = -height;   /* top down */
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = 32;
    bmi->bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(w->hdc, 0, 0, (DWORD)width, (DWORD)height, 0, 0, 0, (UINT)height, bgra, bmi, DIB_RGB_COLORS);
}

void cui__plat_metrics(cui_app *app, float *wpt, float *hpt, float *scale, int *fb_w, int *fb_h) {
    cui__win32 *w = cui__w(app);
    *scale = w->scale;
    *fb_w = w->width; *fb_h = w->height;
    *wpt = (float)w->width / w->scale;
    *hpt = (float)w->height / w->scale;
}

void cui__plat_set_title(cui_app *app, const char *title) {
    WCHAR buf[512];
    MultiByteToWideChar(CP_UTF8, 0, title, -1, buf, 512);
    SetWindowTextW(cui__w(app)->hwnd, buf);
}

void cui__plat_set_size(cui_app *app, int width, int height) {
    cui__win32 *w = cui__w(app);
    RECT f = cui__win32_frame(w->hwnd, app->desc.custom_titlebar);
    int fw = (int)(width * w->scale) + (f.right - f.left);
    int fh = (int)(height * w->scale) + (f.bottom - f.top);
    SetWindowPos(w->hwnd, NULL, 0, 0, fw, fh, SWP_NOMOVE | SWP_NOZORDER);
}

void *cui__plat_native(cui_app *app) { return cui__w(app)->hwnd; }

void cui__plat_wait(cui_app *app, double timeout) {
    if (timeout != 0) {
        /* QS_ALLINPUT without QS_RAWINPUT: CUI does not register for raw input, and Wine
         * leaves that bit set, which made every wait return at once */
        DWORD mask = QS_KEY | QS_MOUSE | QS_POSTMESSAGE | QS_TIMER | QS_PAINT | QS_SENDMESSAGE | QS_HOTKEY | QS_ALLPOSTMESSAGE;
        cui__win32 *w = cui__w(app);
        if (timeout > 0 && !w->timer) {
            /* a plain timed wait rounds up to the 15.6 ms system tick, which turns 60 Hz pacing into 30 to 50 */
            PFN_CreateWaitableTimerExW cwt = (PFN_CreateWaitableTimerExW)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateWaitableTimerExW");
            if (cwt) w->timer = cwt(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
            if (!w->timer) w->timer = CreateWaitableTimerW(NULL, TRUE, NULL);
        }
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(timeout * 1e7);   /* relative, in 100 ns */
        if (timeout > 0 && w->timer && SetWaitableTimer(w->timer, &due, 0, NULL, NULL, FALSE))
            MsgWaitForMultipleObjectsEx(1, &w->timer, INFINITE, mask, MWMO_INPUTAVAILABLE);
        else
            MsgWaitForMultipleObjectsEx(0, NULL, timeout < 0 ? INFINITE : (DWORD)(timeout * 1000.0 + 0.5), mask, MWMO_INPUTAVAILABLE);
    }
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { app->running = false; break; }
        if (msg.message == WM_NULL) app->woken = true;   /* (another thread's wake: PostMessage(WM_NULL)) */
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool cui__plat_present_part(cui_app *app, const void *bgra, int w, int h, int stride, int x, int y, int pw, int ph) {
    (void)app; (void)bgra; (void)w; (void)h; (void)stride; (void)x; (void)y; (void)pw; (void)ph;
    return false;   /* the whole buffer is shown each time */
}

double cui__plat_refresh_hz(cui_app *app) {
    return GetDeviceCaps(cui__w(app)->hdc, VREFRESH);   /* 0 or 1 means the hardware default: unknown */
}

void cui__plat_gl_release(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w->glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(w->glrc); w->glrc = NULL; }
}

void cui__plat_maximize(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w && w->hwnd) { cui__win32_transition(app); ShowWindow(w->hwnd, SW_SHOWMAXIMIZED); }
}

void cui__plat_minimize(cui_app *app) { cui__win32_transition(app); ShowWindow(cui__w(app)->hwnd, SW_MINIMIZE); }

void cui__plat_toggle_fullscreen(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w->full) {
        MONITORINFO mi = { sizeof mi };
        w->full_place.length = sizeof w->full_place;
        if (!GetWindowPlacement(w->hwnd, &w->full_place) || !GetMonitorInfo(MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
        w->full_style = GetWindowLongW(w->hwnd, GWL_STYLE);
        SetWindowLongW(w->hwnd, GWL_STYLE, (w->full_style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
        SetWindowPos(w->hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        w->full = true;
    } else {
        SetWindowLongW(w->hwnd, GWL_STYLE, w->full_style);
        SetWindowPlacement(w->hwnd, &w->full_place);
        SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        w->full = false;
    }
}

bool cui__plat_is_fullscreen(cui_app *app) { return cui__w(app)->full; }
void cui__plat_restore(cui_app *app) { cui__win32_transition(app); ShowWindow(cui__w(app)->hwnd, SW_RESTORE); }
void cui__plat_hide(cui_app *app) { ShowWindow(cui__w(app)->hwnd, SW_HIDE); }
void cui__plat_activate(cui_app *app) {
    HWND hwnd = cui__w(app)->hwnd;
    if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOW);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);   /* (Windows may only flash its taskbar button when another program has the foreground) */
}

cui_window_state cui__plat_window_state(cui_app *app) {
    HWND hwnd = cui__w(app)->hwnd;
    return IsIconic(hwnd) ? CUI_WINDOW_MINIMIZED : IsZoomed(hwnd) ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
}

/* Window placements are in workspace coordinates: screen coordinates less the taskbars along
 * the top and the left of the window's monitor. This is that offset for a monitor. */
static POINT cui__win32_work_offset(HMONITOR monitor) {
    POINT o = { 0, 0 };
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(monitor, &mi)) {
        o.x = mi.rcWork.left - mi.rcMonitor.left;
        o.y = mi.rcWork.top - mi.rcMonitor.top;
    }
    return o;
}

typedef struct cui__win32_workspace_search {
    RECT workspace;     /* the rectangle in workspace coordinates */
    POINT offset;
    bool found;
} cui__win32_workspace_search;

/* Takes the monitor that a workspace rectangle lands on when converted with that monitor's own
 * offset: the monitor itself cannot be read from workspace coordinates. */
static BOOL CALLBACK cui__win32_workspace_monitor(HMONITOR monitor, HDC dc, LPRECT bounds, LPARAM data) {
    (void)dc; (void)bounds;
    cui__win32_workspace_search *search = (cui__win32_workspace_search *)data;
    POINT o = cui__win32_work_offset(monitor);
    RECT screen = search->workspace;
    OffsetRect(&screen, o.x, o.y);
    if (MonitorFromRect(&screen, MONITOR_DEFAULTTONEAREST) != monitor) return TRUE;
    search->offset = o;
    search->found = true;
    return FALSE;
}

/* The offset from workspace to screen coordinates for a rectangle in workspace coordinates. */
static POINT cui__win32_workspace_offset(const RECT *workspace) {
    cui__win32_workspace_search search;
    memset(&search, 0, sizeof search);
    search.workspace = *workspace;
    EnumDisplayMonitors(NULL, NULL, cui__win32_workspace_monitor, (LPARAM)&search);
    return search.found ? search.offset : cui__win32_work_offset(MonitorFromRect(workspace, MONITOR_DEFAULTTONEAREST));
}

void cui__plat_set_position(cui_app *app, int x, int y) {
    HWND hwnd = cui__w(app)->hwnd;
    RECT f = cui__win32_frame(hwnd, app->desc.custom_titlebar);
    if (!IsIconic(hwnd) && !IsZoomed(hwnd)) {
        SetWindowPos(hwnd, NULL, x + f.left, y + f.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return;
    }
    /* move the normal rectangle: the window keeps its state and goes there when restored */
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    if (!GetWindowPlacement(hwnd, &wp)) return;
    RECT r = wp.rcNormalPosition;
    RECT moved = { x + f.left, y + f.top, x + f.left + (r.right - r.left), y + f.top + (r.bottom - r.top) };
    POINT o = cui__win32_work_offset(MonitorFromRect(&moved, MONITOR_DEFAULTTONEAREST));
    OffsetRect(&moved, -o.x, -o.y);
    wp.rcNormalPosition = moved;
    wp.showCmd = IsIconic(hwnd) ? SW_SHOWMINNOACTIVE : SW_SHOWMAXIMIZED;
    SetWindowPlacement(hwnd, &wp);
}

void cui__plat_placement(cui_app *app, cui_window_placement *out) {
    cui__win32 *w = cui__w(app);
    /* the normal rectangle, which also outlasts a snap to half the screen, as Windows' own
     * windows remember it */
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    if (!GetWindowPlacement(w->hwnd, &wp)) return;
    RECT r = wp.rcNormalPosition, f = cui__win32_frame(w->hwnd, app->desc.custom_titlebar);
    POINT o = cui__win32_workspace_offset(&r);
    out->x = r.left + o.x - f.left;
    out->y = r.top + o.y - f.top;
    out->width = (int)((float)(r.right - r.left - (f.right - f.left)) / w->scale + 0.5f);
    out->height = (int)((float)(r.bottom - r.top - (f.bottom - f.top)) / w->scale + 0.5f);
    out->has_position = true;
    bool maximized = IsZoomed(w->hwnd) || (IsIconic(w->hwnd) && (wp.flags & WPF_RESTORETOMAXIMIZED));
    out->state = maximized ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
}

/* Win32 custom_titlebar: native move/snap via WM_NCLBUTTONDOWN HTCAPTION; the app draws its own buttons. */
void cui__plat_drag_window(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hwnd || !app->desc.custom_titlebar) return;
    ReleaseCapture();
    cui_input_mouse_button(app->ui, CUI_MOUSE_LEFT, false);
    SendMessageW(w->hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
}

void cui__plat_titlebar_double_click(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hwnd || !app->desc.custom_titlebar || app->desc.fixed_size) return;
    cui__win32_transition(app);
    ShowWindow(w->hwnd, IsZoomed(w->hwnd) ? SW_RESTORE : SW_SHOWMAXIMIZED);
}

float cui__plat_titlebar_buttons_end(cui_app *app) { (void)app; return 0; }
void cui__plat_zoom_changed(cui_app *app) { (void)app; }   /* WM_GETMINMAXINFO reads the zoom */

/* A CF_DIB bitmap (BITMAPINFOHEADER, then the masks for BI_BITFIELDS, then the rows, bottom-up when the
 * height is positive) as RGBA, then PNG; 24 and 32 bits a pixel only (what screenshots and browsers put) */
static unsigned char *cui__win32_dib_png(const unsigned char *dib, size_t size, size_t max_bytes, size_t *len) {
    if (size < sizeof(BITMAPINFOHEADER)) return NULL;
    const BITMAPINFOHEADER *bi = (const BITMAPINFOHEADER *)dib;
    LONG w = bi->biWidth, h = bi->biHeight < 0 ? -bi->biHeight : bi->biHeight;
    int bpp = bi->biBitCount;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || (bpp != 24 && bpp != 32)) return NULL;
    if (bi->biCompression != BI_RGB && !(bi->biCompression == BI_BITFIELDS && bpp == 32)) return NULL;
    size_t head = bi->biSize + (bi->biCompression == BI_BITFIELDS && bi->biSize == sizeof(BITMAPINFOHEADER) ? 12 : 0);
    size_t row = (((size_t)w * (size_t)bpp + 31) / 32) * 4;
    if (head > size || row * (size_t)h > size - head || (size_t)w * (size_t)h * 4 > max_bytes * 4) return NULL;
    unsigned char *rgba = malloc((size_t)w * (size_t)h * 4);
    if (!rgba) return NULL;
    bool alpha = false;   /* 32 bits with every alpha 0: the alpha is unused */
    for (LONG y = 0; y < h; y++) {
        const unsigned char *src = dib + head + row * (size_t)(bi->biHeight > 0 ? h - 1 - y : y);
        unsigned char *dst = rgba + (size_t)y * (size_t)w * 4;
        for (LONG x = 0; x < w; x++, src += bpp / 8, dst += 4) {
            dst[0] = src[2]; dst[1] = src[1]; dst[2] = src[0];
            dst[3] = bpp == 32 ? src[3] : 255;
            alpha |= bpp == 32 && src[3];
        }
    }
    if (bpp == 32 && !alpha) for (size_t i = 3; i < (size_t)w * (size_t)h * 4; i += 4) rgba[i] = 255;
    unsigned char *png = cui__png_encode(rgba, (int)w, (int)h, (int)w * 4, len);
    free(rgba);
    if (png && *len > max_bytes) { free(png); png = NULL; *len = 0; }
    return png;
}

unsigned char *cui__plat_clipboard_image_raw(cui_app *app, size_t max_bytes, size_t *len, int *format) {
    cui__win32 *w = cui__w(app);
    *len = 0;
    *format = CUI_CLIP_NONE;
    if (!OpenClipboard(w->hwnd)) return NULL;
    unsigned char *out = NULL;
    UINT png = RegisterClipboardFormatW(L"PNG");
    HANDLE h;
    if (IsClipboardFormatAvailable(CF_HDROP)) {   /* files: cui_app_clipboard_files */
    } else if (png && (h = GetClipboardData(png))) {
        SIZE_T n = GlobalSize(h);
        const void *p = GlobalLock(h);
        if (p && n && n <= max_bytes && (out = malloc(n))) { memcpy(out, p, n); *len = n; *format = CUI_CLIP_PNG; }
        if (p) GlobalUnlock(h);
    } else if ((h = GetClipboardData(CF_DIB))) {   /* the bitmap as it is: made PNG by cui__plat_image_png */
        SIZE_T n = GlobalSize(h);
        const unsigned char *p = GlobalLock(h);
        if (p && n && n <= max_bytes && (out = malloc(n))) { memcpy(out, p, n); *len = n; *format = CUI_CLIP_DIB; }
        if (p) GlobalUnlock(h);
    }
    CloseClipboard();
    return out;
}

unsigned char *cui__plat_image_png(int format, const unsigned char *data, size_t n, size_t max_bytes, size_t *len) {
    *len = 0;
    return format == CUI_CLIP_DIB ? cui__win32_dib_png(data, n, max_bytes, len) : NULL;
}

/* "HTML Format": lines of numbers first ("StartFragment:000123"), then UTF-8; the fragment is what was copied */
char *cui__plat_clipboard_html(cui_app *app, size_t max_bytes) {
    cui__win32 *w = cui__w(app);
    UINT format = RegisterClipboardFormatW(L"HTML Format");
    if (!format || !OpenClipboard(w->hwnd)) return NULL;
    char *out = NULL;
    HANDLE h = GetClipboardData(format);
    const char *p = h ? (const char *)GlobalLock(h) : NULL;
    if (p) {
        size_t size = GlobalSize(h), n = 0, at[2] = { 0, 0 };
        while (n < size && p[n]) n++;
        static const char *const names[2] = { "StartFragment:", "EndFragment:" };
        for (int k = 0; k < 2; k++) {
            size_t len = strlen(names[k]);
            for (size_t i = 0; i + len < n && i < 512; i++) {
                if (memcmp(p + i, names[k], len)) continue;
                for (i += len; i < n && p[i] >= '0' && p[i] <= '9' && at[k] <= n; i++) at[k] = at[k] * 10 + (size_t)(p[i] - '0');
                break;
            }
        }
        if (at[0] < at[1] && at[1] <= n && at[1] - at[0] <= max_bytes && (out = malloc(at[1] - at[0] + 1))) {
            memcpy(out, p + at[0], at[1] - at[0]);
            out[at[1] - at[0]] = 0;
        }
        GlobalUnlock(h);
    }
    CloseClipboard();
    return out;
}

char *cui__plat_clipboard_files(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!OpenClipboard(w->hwnd)) return NULL;
    char *out = NULL;
    HANDLE h = GetClipboardData(CF_HDROP);
    HDROP drop = h ? (HDROP)GlobalLock(h) : NULL;
    if (drop) {
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        size_t cap = 0, n = 0;
        for (UINT i = 0; i < count && i < 256; i++) {
            WCHAR path[32768];
            if (!DragQueryFileW(drop, i, path, 32768)) continue;
            int u = WideCharToMultiByte(CP_UTF8, 0, path, -1, NULL, 0, NULL, NULL);
            if (u <= 0) continue;
            if (n + (size_t)u + 1 > cap) {
                size_t c = (n + (size_t)u + 1) * 2;
                char *p = realloc(out, c);
                if (!p) break;
                out = p;
                cap = c;
            }
            WideCharToMultiByte(CP_UTF8, 0, path, -1, out + n, u, NULL, NULL);
            n += (size_t)u - 1;
            out[n++] = '\n';
            out[n] = 0;
        }
        GlobalUnlock(h);
    }
    CloseClipboard();
    return out;
}
