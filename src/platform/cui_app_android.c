/* Android backend. NativeActivity (android_native_app_glue) for the window
 * and input queue, EGL for OpenGL ES, ANativeWindow locking for the software
 * renderer. JNI for the few things the NDK C API cannot do (opening URLs,
 * soft-keyboard characters). Touch maps to the mouse: first finger = left
 * button. The whole CUI loop runs inside android_main, which IS the app's
 * UI thread as far as the glue is concerned. */
#include "cui_platform.h"

#include <android/native_activity.h>
#include <android/keycodes.h>
#include <android_native_app_glue.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <jni.h>
#include <android/log.h>
#include <pthread.h>
#include <time.h>
#include <stdlib.h>

typedef struct android_app android_app;

typedef struct {
    struct android_app *act;
    EGLDisplay egl_dpy;
    EGLContext egl_ctx;
    EGLSurface egl_surf;
    EGLConfig egl_cfg;
    int width, height;     /* window size in pixels */
    float scale;
    int down_x, down_y;    /* last finger position in window pixels */
    bool has_pointer;
    int tracked_id;        /* motion pointer id that owns the mouse (-1 none) */
    bool vsync;            /* swap interval to reapply when the surface is recreated */
    bool kb_shown;         /* soft keyboard requested for the current editing session */
    int ges_w, ges_h;      /* window size when the current gesture went down */
} cui__android;

static cui__android *cui__a(cui_app *app) { return app->plat; }

/* set by android_main before cui__plat_init runs */
static android_app *cui__android_activity;

double cui__plat_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

const char *cui__plat_name(void) { return "android"; }

int cui__plat_system_dark(void) { return -1; }

/* ---- JNI helpers ---- */

static JNIEnv *cui__android_jni(struct android_app *act) {
    JNIEnv *env = NULL;
    if ((*act->activity->vm)->AttachCurrentThread(act->activity->vm, &env, NULL) == JNI_OK) return env;
    return NULL;
}

bool cui__plat_open_url(const char *url) {
    android_app *act = cui__android_activity;
    if (!act) return false;
    JNIEnv *env = cui__android_jni(act);
    if (!env) return false;
    bool ok = false;
    jstring jurl = (*env)->NewStringUTF(env, url);
    jclass uri_cls = (*env)->FindClass(env, "android/net/Uri");
    jmethodID parse = uri_cls ? (*env)->GetStaticMethodID(env, uri_cls, "parse",
        "(Ljava/lang/String;)Landroid/net/Uri;") : NULL;
    jobject juri = (uri_cls && parse) ? (*env)->CallStaticObjectMethod(env, uri_cls, parse, jurl) : NULL;
    jclass intent_cls = juri ? (*env)->FindClass(env, "android/content/Intent") : NULL;
    jmethodID new_intent = intent_cls ? (*env)->GetMethodID(env, intent_cls, "<init>",
        "(Ljava/lang/String;Landroid/net/Uri;)V") : NULL;
    if (intent_cls && new_intent) {
        jstring action = (*env)->NewStringUTF(env, "android.intent.action.VIEW");
        jobject intent = (*env)->NewObject(env, intent_cls, new_intent, action, juri);
        if (intent) {
            jclass clazz = (*env)->GetObjectClass(env, act->activity->clazz);
            jmethodID start = (*env)->GetMethodID(env, clazz, "startActivity",
                "(Landroid/content/Intent;)V");
            if (start) (*env)->CallVoidMethod(env, act->activity->clazz, start, intent);
            (*env)->DeleteLocalRef(env, clazz);
        }
        /* ActivityNotFoundException (nothing handles the URL) or a lookup
         * failure clears to ok=false; only an unexceptional launch is true */
        if (!(*env)->ExceptionCheck(env)) ok = true;
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        (*env)->DeleteLocalRef(env, action);
        if (intent) (*env)->DeleteLocalRef(env, intent);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (juri) (*env)->DeleteLocalRef(env, juri);
    if (uri_cls) (*env)->DeleteLocalRef(env, uri_cls);
    if (intent_cls) (*env)->DeleteLocalRef(env, intent_cls);
    (*env)->DeleteLocalRef(env, jurl);
    return ok;
}

bool cui__plat_file_dialog(cui_app *app, const cui_file_dialog_opts *o, char *out, size_t cap) {
    (void)app; (void)o;
    if (cap) out[0] = 0;
    return false;
}

/* ---- clipboard: ClipboardManager over JNI ---- */

static char *cui__android_clip_buf;   /* get_clipboard result, freed on next read */

/* standard UTF-8 -> UTF-16 (surrogate pairs for supplementary code points);
 * returns the number of jchar units written, or -1 if buf is too small. Used by
 * nativeGetDocument, which must NewString (not NewStringUTF) so emoji and other
 * supplementary characters survive. */
static ssize_t cui__android_utf8_to_utf16(const char *s, jchar *buf, ssize_t cap) {
    const unsigned char *p = (const unsigned char *)s;
    ssize_t n = 0;
    while (*p) {
        unsigned int c;
        if (p[0] < 0x80) { c = p[0]; p += 1; }
        else if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            c = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F);
            if (c < 0x80) goto malformed;   /* overlong */
            p += 2;
        }
        else if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            c = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            if (c < 0x800 || (c >= 0xD800 && c <= 0xDFFF)) goto malformed;   /* overlong or surrogate */
            p += 3;
        }
        else if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) {
            c = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            if (c < 0x10000 || c > 0x10FFFF) goto malformed;   /* overlong or out of range */
            p += 4;
        }
        else {
malformed:
            c = 0xFFFD; p += 1;   /* malformed: one byte, U+FFFD, keep scanning */
        }
        if (n + 2 > cap) return -1;
        if (c >= 0x10000) {
            c -= 0x10000;
            buf[n++] = (jchar)(0xD800 + (c >> 10));
            buf[n++] = (jchar)(0xDC00 + (c & 0x3FF));
        } else buf[n++] = (jchar)c;
    }
    return n;
}

/* UTF-16 -> standard UTF-8 (handles surrogate pairs), like nativeCommitText */
static char *cui__android_utf16_to_utf8(JNIEnv *env, jstring js) {
    jsize len = (*env)->GetStringLength(env, js);
    const jchar *u16 = (*env)->GetStringChars(env, js, NULL);
    if (!u16) return NULL;
    char *utf8 = malloc((size_t)len * 4 + 1);
    if (utf8) {
        int n = 0;
        for (jsize i = 0; i < len; ) {
            unsigned int c = u16[i++];
            if (c >= 0xD800 && c <= 0xDBFF && i < len && u16[i] >= 0xDC00 && u16[i] <= 0xDFFF)
                c = 0x10000 + ((c - 0xD800) << 10) + (u16[i++] - 0xDC00);
            else if (c >= 0xD800 && c <= 0xDFFF)
                continue; /* lone surrogate: skip */
            if (c < 0x80) utf8[n++] = (char)c;
            else if (c < 0x800) { utf8[n++] = (char)(0xC0 | (c >> 6)); utf8[n++] = (char)(0x80 | (c & 0x3F)); }
            else if (c < 0x10000) { utf8[n++] = (char)(0xE0 | (c >> 12)); utf8[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); utf8[n++] = (char)(0x80 | (c & 0x3F)); }
            else { utf8[n++] = (char)(0xF0 | (c >> 18)); utf8[n++] = (char)(0x80 | ((c >> 12) & 0x3F)); utf8[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); utf8[n++] = (char)(0x80 | (c & 0x3F)); }
        }
        utf8[n] = 0;
    }
    (*env)->ReleaseStringChars(env, js, u16);
    return utf8;
}

/* next code point from a NUL-terminated UTF-8 string; advances *pp past it.
 * A malformed lead byte, a truncated sequence, or a missing/invalid
 * continuation byte yields U+FFFD and consumes exactly one byte, so the
 * scan always stops at the NUL. Overlong encodings, surrogates and values
 * beyond U+10FFFF are rejected too, consuming the whole sequence. */
static unsigned int cui__android_utf8_next(const char **pp) {
    static const unsigned int minv[] = {0, 0x80, 0x800, 0x10000};
    const unsigned char *p = (const unsigned char *)*pp;
    unsigned int b = *p++;
    unsigned int c;
    int len;
    if (b < 0x80) { *pp = (const char *)p; return b; }
    if ((b & 0xE0) == 0xC0) { c = b & 0x1F; len = 1; }
    else if ((b & 0xF0) == 0xE0) { c = b & 0x0F; len = 2; }
    else if ((b & 0xF8) == 0xF0) { c = b & 0x07; len = 3; }
    else { *pp = (const char *)p; return 0xFFFD; }
    for (int i = 0; i < len; i++) {
        if (p[i] == 0 || (p[i] & 0xC0) != 0x80) { *pp = (const char *)p; return 0xFFFD; }
        c = (c << 6) | (p[i] & 0x3F);
    }
    *pp = (const char *)p + len;
    if (c < minv[len] || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0xFFFD;
    return c;
}

static void cui__android_set_clipboard(void *user, const char *utf8) {
    (void)user;
    android_app *act = cui__android_activity;
    if (!act || !utf8) return;
    JNIEnv *env = cui__android_jni(act);
    if (!env) return;
    /* NewStringUTF expects modified UTF-8 and mangles supplementary code
     * points; NewString takes UTF-16, so count then convert. Decode is
     * strict about continuation bytes and never steps past the NUL: a
     * truncated sequence or a stray byte 0x80-0xBF becomes one replacement
     * character, matching the lone-surrogate care of the JNI text path. */
    size_t nchars = 0;
    for (const char *p = utf8; *p; )
        nchars += cui__android_utf8_next(&p) >= 0x10000 ? 2 : 1;
    jchar *u16 = malloc((nchars + 1) * sizeof *u16);
    if (!u16) return;
    size_t w = 0;
    for (const char *p = utf8; *p; ) {
        unsigned int c = cui__android_utf8_next(&p);
        if (c >= 0x10000) {
            c -= 0x10000;
            u16[w++] = (jchar)(0xD800 + (c >> 10));
            u16[w++] = (jchar)(0xDC00 + (c & 0x3FF));
        } else {
            u16[w++] = (jchar)c;
        }
    }
    jstring jtext = (*env)->NewString(env, u16, (jsize)w);
    free(u16);
    if (!jtext || (*env)->ExceptionCheck(env)) { if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env); return; }
    jclass ctx_cls = (*env)->GetObjectClass(env, act->activity->clazz);
    /* CLIPBOARD_SERVICE lives on android/content/Context: the field must be read
     * through THAT class — CheckJNI aborts with "static jfieldID not valid for
     * class CuiActivity" when the inherited field is used via the subclass */
    jclass context_cls = (*env)->FindClass(env, "android/content/Context");
    jfieldID svc_field = context_cls ? (*env)->GetStaticFieldID(env, context_cls, "CLIPBOARD_SERVICE",
        "Ljava/lang/String;") : NULL;
    jstring svc = svc_field ? (*env)->GetStaticObjectField(env, context_cls, svc_field) : NULL;
    jmethodID get_sys = svc ? (*env)->GetMethodID(env, ctx_cls, "getSystemService",
        "(Ljava/lang/String;)Ljava/lang/Object;") : NULL;
    jobject cm = (svc && get_sys) ? (*env)->CallObjectMethod(env, act->activity->clazz, get_sys, svc) : NULL;
    if (cm) {
        jclass cm_cls = (*env)->GetObjectClass(env, cm);
        jmethodID set = (*env)->GetMethodID(env, cm_cls, "setPrimaryClip",
            "(Landroid/content/ClipData;)V");
        jclass cd_cls = (*env)->FindClass(env, "android/content/ClipData");
        jmethodID new_cd = cd_cls ? (*env)->GetStaticMethodID(env, cd_cls, "newPlainText",
            "(Ljava/lang/CharSequence;Ljava/lang/CharSequence;)Landroid/content/ClipData;") : NULL;
        if (set && new_cd) {
            jobject cd = (*env)->CallStaticObjectMethod(env, cd_cls, new_cd, NULL, jtext);
            if (cd && !(*env)->ExceptionCheck(env))
                (*env)->CallVoidMethod(env, cm, set, cd);
            if (cd) (*env)->DeleteLocalRef(env, cd);
        }
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        if (cd_cls) (*env)->DeleteLocalRef(env, cd_cls);
        (*env)->DeleteLocalRef(env, cm_cls);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, ctx_cls);
    if (context_cls) (*env)->DeleteLocalRef(env, context_cls);
    if (svc) (*env)->DeleteLocalRef(env, svc);
    if (cm) (*env)->DeleteLocalRef(env, cm);
    (*env)->DeleteLocalRef(env, jtext);
}

static const char *cui__android_get_clipboard(void *user) {
    (void)user;
    android_app *act = cui__android_activity;
    if (!act) return "";
    JNIEnv *env = cui__android_jni(act);
    if (!env) return "";
    /* PushPopLocalFrame discards every local ref created inside with one pop,
     * so no class/method/string leaks accumulate per clipboard read */
    if ((*env)->PushLocalFrame(env, 16) != 0) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return "";
    }
    jclass ctx_cls = (*env)->GetObjectClass(env, act->activity->clazz);
    /* CLIPBOARD_SERVICE lives on android/content/Context: the field must be read
     * through THAT class — CheckJNI aborts with "static jfieldID not valid for
     * class CuiActivity" when the inherited field is used via the subclass */
    jclass context_cls = (*env)->FindClass(env, "android/content/Context");
    jfieldID svc_field = context_cls ? (*env)->GetStaticFieldID(env, context_cls, "CLIPBOARD_SERVICE",
        "Ljava/lang/String;") : NULL;
    jstring svc = svc_field ? (*env)->GetStaticObjectField(env, context_cls, svc_field) : NULL;
    jmethodID get_sys = svc ? (*env)->GetMethodID(env, ctx_cls, "getSystemService",
        "(Ljava/lang/String;)Ljava/lang/Object;") : NULL;
    jobject cm = (svc && get_sys) ? (*env)->CallObjectMethod(env, act->activity->clazz, get_sys, svc) : NULL;
    char *result = NULL;
    if (cm) {
        jclass cm_cls = (*env)->GetObjectClass(env, cm);
        jmethodID get_primary = (*env)->GetMethodID(env, cm_cls, "getPrimaryClip",
            "()Landroid/content/ClipData;");
        jobject cd = get_primary ? (*env)->CallObjectMethod(env, cm, get_primary) : NULL;
        if (cd) {
            jmethodID item_at = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cd),
                "getItemAt", "(I)Landroid/content/ClipData$Item;");
            jmethodID count = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, cd), "getItemCount", "()I");
            jint n = count ? (*env)->CallIntMethod(env, cd, count) : 0;
            jobject item = (item_at && n > 0) ? (*env)->CallObjectMethod(env, cd, item_at, (jint)0) : NULL;
            if (item) {
                jmethodID get_text = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, item),
                    "coerceToText", "(Landroid/content/Context;)Ljava/lang/CharSequence;");
                jobject text = get_text ? (*env)->CallObjectMethod(env, item, get_text,
                    act->activity->clazz) : NULL;
                if (text) {
                    jmethodID to_str = (*env)->GetMethodID(env, (*env)->GetObjectClass(env, text),
                        "toString", "()Ljava/lang/String;");
                    jstring jstr = to_str ? (*env)->CallObjectMethod(env, text, to_str) : NULL;
                    if (jstr && !(*env)->ExceptionCheck(env)) {
                        /* GetStringUTFChars is modified UTF-8 (emoji become
                         * 6-byte surrogate encodings); read UTF-16 and convert
                         * to standard UTF-8. Heap-allocated, no 64 KiB cap —
                         * cui cores at 8 MiB on its own. */
                        result = cui__android_utf16_to_utf8(env, jstr);
                    }
                }
            }
        }
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    }
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->PopLocalFrame(env, NULL);
    free(cui__android_clip_buf);
    cui__android_clip_buf = result;
    return result ? result : "";
}

/* ---- soft keyboard ---- */

static cui_key cui__android_key(int32_t code); /* defined below; used by the textq drain */
static int cui__android_mods(int32_t meta);    /* defined below; used by the textq drain */
static void cui__android_show_kb_reset(struct android_app *act); /* defined below; used by the doc publish (field change) */
static void cui__android_window_origin(struct android_app *act); /* defined below; cmd handler */
static int cui__android_field_gen; /* defined with the textq: bumped on a field change, stamped onto queued items */

/* ---- IME document mirror (message passing only) ----
 * The core hands the focused field's document here once per frame through the
 * set_edit_doc hook (glue thread); the mutex-guarded snapshot below is the ONLY copy that
 * crosses threads. The UI thread's JNI (nativeGetDocument) reads a copy under the lock and
 * Java-side selection reports push a "\x07<start_cp>,<end_cp>" tag item into the textq; no
 * JNI path ever dereferences ui->edit or its buffer. */
static struct {
    pthread_mutex_t lock;
    char *doc;      /* growable: the whole document, no 8192 window */
    int cap;
    int start_cp, end_cp;
    bool valid;
    bool changed;   /* set by every publish; consumed by cui__android_push_editing_state */
    bool password;  /* the snapshot is a placeholder mirror of a password field */
    int gen;        /* bumped by every publish: identifies one snapshot */
    int applied_seq; /* highest IME delta (\x05 seq) applied; returned in the snapshot */
    const void *edit; /* which edit published the snapshot: detects a field change */
} cui__android_doc = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0, 0, false, false, false, 0, 0, NULL };

static void cui__android_doc_publish(void *user, const char *utf8, int start_cp, int end_cp, bool password, const void *edit) {
    (void)user;
    bool valid = utf8 != NULL;
    pthread_mutex_lock(&cui__android_doc.lock);
    bool differs = valid != cui__android_doc.valid
        || password != cui__android_doc.password
        || start_cp != cui__android_doc.start_cp || end_cp != cui__android_doc.end_cp
        || (valid && strcmp(utf8, cui__android_doc.doc) != 0);
    /* the text, selection and validity commit TOGETHER, and only once the copy
     * succeeded: a failed allocation leaves the old snapshot untouched (it is
     * invalidated below, and the new field is reseeded from its next publish) */
    bool stored = !valid;   /* an invalid publish has nothing to copy */
    if (valid) {
        size_t n = strlen(utf8) + 1;
        if (n > (size_t)cui__android_doc.cap) {
            int cap = cui__android_doc.cap ? cui__android_doc.cap : 256;
            while ((size_t)cap < n) cap *= 2;
            char *grown = realloc(cui__android_doc.doc, (size_t)cap);
            if (grown) { cui__android_doc.doc = grown; cui__android_doc.cap = cap; }
        }
        if ((size_t)cui__android_doc.cap >= n) {
            memcpy(cui__android_doc.doc, utf8, n);
            stored = true;
        }
    }
    if (stored) {
        cui__android_doc.start_cp = start_cp;
        cui__android_doc.end_cp = end_cp;
        cui__android_doc.password = password;
        cui__android_doc.valid = valid;
        if (differs) cui__android_doc.changed = true;
    } else {
        /* cannot mirror this document: publish nothing rather than stale bytes,
         * and make sure the next successful publish is sent */
        if (cui__android_doc.doc) cui__android_doc.doc[0] = 0;
        cui__android_doc.valid = false;
        cui__android_doc.changed = true;
    }
    cui__android_doc.gen++;
    bool field_changed = edit != cui__android_doc.edit;
    cui__android_doc.edit = edit;
    if (field_changed) cui__android_field_gen++;
    pthread_mutex_unlock(&cui__android_doc.lock);
    /* a different field took focus with the keyboard up: finish the composition and
     * restart the IME so the old field's composing text and offsets cannot reach it */
    if (field_changed) cui__android_show_kb_reset(cui__android_activity);
}

/* the core reports the focused edit's caret rect each frame (view-local px); the
 * Java side turns it into CursorAnchorInfo for the IME's magnifier and preview.
 * The method ID is cached: this runs every frame and a per-frame lookup costs a
 * string search in the JVM's method table */
static void cui__android_text_rect_hook(void *user, cui_rect caret) {
    static jmethodID setCaretRect;   /* stable for the process: one class loader */
    static bool setCaretRect_missing;   /* the class without the method stays without it */
    cui_app *app = user;
    cui__android *a = cui__a(app);
    JNIEnv *env = cui__android_jni(a->act);
    if (!env) return;
    if ((*env)->PushLocalFrame(env, 8) != 0) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return;
    }
    jclass cls = (*env)->GetObjectClass(env, a->act->activity->clazz);
    jmethodID m = setCaretRect;
    if (!m && !setCaretRect_missing) {
        m = cls ? (*env)->GetMethodID(env, cls, "setCaretRect", "(FFFF)V") : NULL;
        if (m) setCaretRect = m;
        else setCaretRect_missing = true;
    }
    if (m && !(*env)->ExceptionCheck(env))
        /* the core reports UI points; CursorAnchorInfo is in window px (the Java
         * view covers the window, so view-local == window px) */
        (*env)->CallVoidMethod(env, a->act->activity->clazz, m,
                               (jfloat)(caret.x * a->scale), (jfloat)(caret.y * a->scale),
                               (jfloat)(caret.w * a->scale), (jfloat)(caret.h * a->scale));
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    (*env)->PopLocalFrame(env, NULL);
}

 /* After each frame's drain: when the mirror changed since what Java last saw, send the
 * document + selection over ("setEditingState", Flutter's TextInput.setEditingState).
 * CuiActivity suppresses the echo (it matches what it last forwarded), so the IME's
 * composing span and suggestion strip stay in step with edits made native-side
 * (arrows, taps, a paste by a hardware shortcut). Fire-and-forget; no JNI reads ui. */
static void cui__android_push_editing_state(struct android_app *act) {
    pthread_mutex_lock(&cui__android_doc.lock);
    int sc = cui__android_doc.start_cp, ec = cui__android_doc.end_cp;
    int gen = cui__android_doc.gen;
    int seq = cui__android_doc.applied_seq;
    char *doc = NULL;
    /* strdup under the same held lock: only a valid, changed snapshot is copied */
    if (cui__android_doc.changed && cui__android_doc.valid && cui__android_doc.doc) {
        doc = strdup(cui__android_doc.doc);
        /* only a delivered snapshot is acknowledged: a failed strdup keeps
         * changed set, so the next push retries it */
        if (doc) cui__android_doc.changed = false;
    }
    pthread_mutex_unlock(&cui__android_doc.lock);
    if (!doc) return;
    JNIEnv *env = cui__android_jni(act);
    if (!env) { free(doc); return; }
    /* NewString (not NewStringUTF): the doc is standard UTF-8, and NewStringUTF
     * expects modified UTF-8 — supplementary characters (emoji) get corrupted,
     * and the echo then disagrees with the Editable forever after */
    jsize u16len = 0;
    jchar *u16 = NULL;
    {
        size_t cap = strlen(doc) + 1;
        u16 = malloc(cap * 2 * sizeof *u16);
        if (u16) u16len = (jsize)cui__android_utf8_to_utf16(doc, u16, (ssize_t)(cap * 2));
        if (u16len < 0) { free(u16); u16 = NULL; }
    }
    free(doc);
    if (!u16) return;
    /* a newer publish arrived while this snapshot was converted: drop it, so
     * an older document can never overwrite text the IME accepted since */
    pthread_mutex_lock(&cui__android_doc.lock);
    bool stale = cui__android_doc.gen != gen;
    /* nothing of this snapshot reaches Java: keep it pending for the next push
     * (a newer publish only overrides it with newer text) */
    if (stale) cui__android_doc.changed = true;
    pthread_mutex_unlock(&cui__android_doc.lock);
    if (stale) { free(u16); return; }
    jstring js = (*env)->NewString(env, u16, u16len);
    free(u16);
    if (!js) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return;
    }
    jclass cls = (*env)->GetObjectClass(env, act->activity->clazz);
    jmethodID m = cls ? (*env)->GetMethodID(env, cls, "setEditingState", "(Ljava/lang/String;III)V") : NULL;
    if (m && !(*env)->ExceptionCheck(env))
        (*env)->CallVoidMethod(env, act->activity->clazz, m, js, (jint)sc, (jint)ec, (jint)seq);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    (*env)->DeleteLocalRef(env, js);
}

/* commitText (swipe typing, accents, emoji) never reaches the NativeActivity
 * input queue and the C API cannot read the characters, so CuiActivity
 * forwards it over JNI from the UI thread; cui__plat_wait drains it on the
 * glue thread each frame. A committed string is prefixed with '\x01' so a
 * text whose first byte is a tag byte ("\u00043" pasted from the IME) cannot
 * be mistaken for a command; command items start '\x02', '\x03', '\x05', '\x07'. */
typedef struct {
    char *s;
    int field_gen;   /* cui__android_field_gen when queued: a commit survives a
                      * focus change only while the field that produced it is
                      * still the one publishing the document */
} cui__android_qitem;

static struct {
    pthread_mutex_t lock;
    cui__android_qitem *items;
    int head, tail, cap;   /* ring of `cap` slots; cap-1 in use */
} cui__android_textq = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0, 0 };

/* bumped whenever a DIFFERENT edit publishes the document: queued items from
 * the old field (typed text, composing deletes, selection reports) must never
 * be consumed by the new one */
static int cui__android_field_gen;

/* grows the ring instead of dropping items: a lost deletion or a lost
 * composition rewrite desyncs the screen from the IME with no recovery */
static bool cui__android_textq_push(const char *utf8) {
    bool ok = false;
    /* every read and write of the generation counter pairs with the doc
     * snapshot's mutex: the publish on the glue thread updates it under that
     * lock, so a stamped item can never straddle a field change */
    pthread_mutex_lock(&cui__android_doc.lock);
    int gen = cui__android_field_gen;
    pthread_mutex_unlock(&cui__android_doc.lock);
    pthread_mutex_lock(&cui__android_textq.lock);
    int cap = cui__android_textq.cap;
    int used = cap ? (cui__android_textq.tail - cui__android_textq.head + cap) % cap : 0;
    if (used == cap - 1 || cap == 0) {
        int newcap = cap ? cap * 2 : 16;
        /* separate allocation: the wrapped ring must be copied in logical
         * order, which realloc cannot do in place */
        cui__android_qitem *grown = malloc((size_t)newcap * sizeof *grown);
        if (grown) {
            for (int i = 0; i < used; i++)
                grown[i] = cui__android_textq.items[(cui__android_textq.head + i) % cap];
            free(cui__android_textq.items);
            cui__android_textq.items = grown;
            cui__android_textq.head = 0;
            cui__android_textq.tail = used;
            cui__android_textq.cap = newcap;
            cap = newcap;
        }
    }
    if (used < cap - 1) {
        char *dup = strdup(utf8);
        if (dup) {
            cui__android_textq.items[cui__android_textq.tail].s = dup;
            cui__android_textq.items[cui__android_textq.tail].field_gen = gen;
            cui__android_textq.tail = (cui__android_textq.tail + 1) % cui__android_textq.cap;
            ok = true;
        }
    }
    pthread_mutex_unlock(&cui__android_textq.lock);
    /* JNI pushes arrive on the UI thread and do not wake the glue thread's
     * ALooper; without this the text sits in the queue until the next poll
     * timeout (cursor blink), visibly delaying it */
    if (cui__android_activity && cui__android_activity->looper)
        ALooper_wake(cui__android_activity->looper);
    return ok;
}

/* a replacement chunk's remainder must stay ahead of events queued after the
 * original item until the whole replacement is consumed, so it goes to the
 * FRONT of the queue: the new head is the wrapped slot just before the current
 * one (a full or zero-capacity ring grows first, keeping the queued items
 * intact and in order). Takes ownership: on success the pointer is stored, on
 * failure it is freed. */
static void cui__android_textq_push_front(char *item) {
    bool ok = false;
    pthread_mutex_lock(&cui__android_doc.lock);
    int gen = cui__android_field_gen;
    pthread_mutex_unlock(&cui__android_doc.lock);
    pthread_mutex_lock(&cui__android_textq.lock);
    int cap = cui__android_textq.cap;
    int used = cap ? (cui__android_textq.tail - cui__android_textq.head + cap) % cap : 0;
    if (used == cap - 1 || cap == 0) {
        int newcap = cap ? cap * 2 : 16;
        /* separate allocation: the wrapped ring must be copied in logical
         * order, which realloc cannot do in place */
        cui__android_qitem *grown = malloc((size_t)newcap * sizeof *grown);
        if (grown) {
            for (int i = 0; i < used; i++)
                grown[i] = cui__android_textq.items[(cui__android_textq.head + i) % cap];
            free(cui__android_textq.items);
            cui__android_textq.items = grown;
            cui__android_textq.head = 0;
            cui__android_textq.tail = used;
            cui__android_textq.cap = newcap;
            cap = newcap;
        }
    }
    if (used < cap - 1) {
        cui__android_textq.head = (cui__android_textq.head + cap - 1) % cap;
        cui__android_textq.items[cui__android_textq.head].s = item;
        cui__android_textq.items[cui__android_textq.head].field_gen = gen;
        ok = true;
    }
    pthread_mutex_unlock(&cui__android_textq.lock);
    if (ok && cui__android_activity && cui__android_activity->looper)
        ALooper_wake(cui__android_activity->looper);
    else if (!ok)
        free(item);
}

/* a commit or forward-delete larger than what the core accepts per frame
 * (256-byte text buffer, 255-per-key kpressed cap) is fed in bounded chunks,
 * one per frame; the remainder stays here, ahead of any later queued events,
 * so order is preserved and nothing is dropped */
static char *cui__android_pending_text;   /* oldest unaccepted commit tail */
static size_t cui__android_pending_off;
static int cui__android_pending_text_gen; /* field generation the tail belongs to */

/* a long \x05 replacement's remainder: it is queued at the end of the text the
 * core ACTUALLY inserted (ui->ime.ins_end_cp) after the preceding chunk applied,
 * not at a position derived from byte counts; only the final chunk applies
 * sel_base/sel_ext. Dropped if the field changed or the core rejected the
 * preceding chunk. */
static struct {
    char *text;          /* remaining insert text, owned */
    int delta_seq, sel_base, sel_ext;
    int field_gen;       /* cui__android_field_gen when the replacement was queued:
                          * the remainder dies with the field it was destined for */
} cui__android_pending_rest;

/* largest prefix of s[..max] that ends on a UTF-8 character boundary */
static size_t cui__android_text_chunk(const char *s, size_t n, size_t max) {
    if (n <= max) return n;
    size_t cut = max;
    while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
    return cut;
}

/* a composing-span delete holds the rest of the queue until a frame has applied its
 * backspaces, and a key with Ctrl, Alt or Meta until a frame has seen the chord:
 * ui->frame when it was drained */
static bool cui__android_held;
static uint64_t cui__android_held_frame;

static void cui__android_textq_drain(cui_app *app) {
    /* the frame-pacing loop calls the wait several times before one frame: returning
     * after the delete is not enough, the next wait would drain the commit behind it
     * into the same frame */
    if (cui__android_held && cui__android_held_frame == app->ui->frame) return;
    cui__android_held = false;
    for (;;) {
        /* deferred commit tail: one bounded chunk per frame, serviced even when
         * the ring is empty, so the commit completes without another keystroke */
        if (cui__android_pending_text) {
            /* the tail belongs to a field that stopped publishing: drop it */
            pthread_mutex_lock(&cui__android_doc.lock);
            bool stale = cui__android_pending_text_gen != cui__android_field_gen;
            pthread_mutex_unlock(&cui__android_doc.lock);
            if (stale) {
                free(cui__android_pending_text);
                cui__android_pending_text = NULL;
                cui__android_pending_off = 0;
                continue;
            }
            size_t len = strlen(cui__android_pending_text);
            size_t room = (size_t)(sizeof(app->ui->text_in) - 1) - app->ui->text_in_len;
            /* the wait path runs several times before one frame: feeding a chunk
             * that does not fit the frame's REMAINING capacity would be dropped
             * by the core, so wait for the next frame instead */
            if (room == 0) return;
            size_t max = room < 200 ? room : 200;
            size_t chunk = cui__android_text_chunk(cui__android_pending_text + cui__android_pending_off,
                len - cui__android_pending_off, max);
            /* the room left is smaller than the next code point: no chunk can be
             * fed without splitting it, so wait for the next frame's capacity */
            if (chunk == 0) return;
            /* a bounded copy, not a NUL in the pending buffer: the remainder
             * after this chunk is still needed */
            char piece[201];
            memcpy(piece, cui__android_pending_text + cui__android_pending_off, chunk);
            piece[chunk] = 0;
            cui_input_text(app->ui, piece);
            cui__android_pending_off += chunk;
            if (cui__android_pending_off >= len) {
                free(cui__android_pending_text);
                cui__android_pending_text = NULL;
                cui__android_pending_off = 0;
            }
            return;
        }
        /* a long replacement's remainder, now that the core consumed the
         * preceding chunk (ui->ime.replace.set was cleared by the frame) */
        if (cui__android_pending_rest.text) {
            if (app->ui->ime.replace.set) return;   /* previous chunk still pending */
            /* the remaining chunks belong to a field that stopped publishing:
             * its deltas must never land in the newly focused one */
            pthread_mutex_lock(&cui__android_doc.lock);
            bool rest_stale = cui__android_pending_rest.field_gen != cui__android_field_gen;
            pthread_mutex_unlock(&cui__android_doc.lock);
            if (rest_stale) {
                free(cui__android_pending_rest.text);
                cui__android_pending_rest.text = NULL;
                return;
            }
            pthread_mutex_lock(&cui__android_doc.lock);
            bool doc_changed = cui__android_doc.changed;
            pthread_mutex_unlock(&cui__android_doc.lock);
            if (!doc_changed) {
                /* the core rejected the preceding chunk: the remaining chunks
                 * would be appended against a desynced caret — drop them */
                free(cui__android_pending_rest.text);
                cui__android_pending_rest.text = NULL;
                return;
            }
            /* the core reports the end of the ACTUAL inserted text here
             * (ui->ime.ins_end_cp, set by the applied chunk last frame):
             * the reported caret may sit inside the remaining suffix, so
             * continuing from it would duplicate text */
            int pos = app->ui->ime.ins_end_cp;
            char tag[96];
            snprintf(tag, sizeof tag, "\x05%d,%d,0:%d,%d\t",
                     cui__android_pending_rest.delta_seq, pos,
                     cui__android_pending_rest.sel_base, cui__android_pending_rest.sel_ext);
            char *joined = malloc(strlen(tag) + strlen(cui__android_pending_rest.text) + 1);
            if (!joined) return;   /* keep the remainder (and its offset): retry next wait */
            strcpy(joined, tag);
            strcat(joined, cui__android_pending_rest.text);
            /* push_front takes ownership; freeing here too would double-free */
            free(cui__android_pending_rest.text);
            cui__android_pending_rest.text = NULL;
            cui__android_textq_push_front(joined);
            continue;   /* the requeued item is drained next iteration */
        }
        pthread_mutex_lock(&cui__android_textq.lock);
        /* occupancy, not a null sentinel: a slot can only be empty because
         * the drain nulled it, which head!=tail already excludes */
        if (cui__android_textq.head == cui__android_textq.tail) {
            pthread_mutex_unlock(&cui__android_textq.lock);
            return;
        }
        char *item = cui__android_textq.items[cui__android_textq.head].s;
        /* a component takes a frame's keys before its text, so a key or a delete
         * behind text waits until a frame has taken that text */
        if ((*item == '\x02' || *item == '\x03') && app->ui->text_in_len > 0) {
            pthread_mutex_unlock(&cui__android_textq.lock);
            return;
        }
        int item_gen = cui__android_textq.items[cui__android_textq.head].field_gen;
        cui__android_textq.items[cui__android_textq.head].s = NULL;
        cui__android_textq.head = (cui__android_textq.head + 1) % cui__android_textq.cap;
        pthread_mutex_unlock(&cui__android_textq.lock);
        /* the field that produced this item no longer publishes the document:
         * a commit, composing delete or selection report from the OLD field must
         * never land in the NEW one (cui__android_show_kb_reset restarted the
         * IME for exactly this reason). The counter is read under the doc
         * snapshot's mutex, the same one the publish bumps it under */
        pthread_mutex_lock(&cui__android_doc.lock);
        int active_gen = cui__android_field_gen;
        pthread_mutex_unlock(&cui__android_doc.lock);
        if (item_gen != active_gen) {
            free(item);
            continue;
        }
        if (*item == '\x02') {
            /* the Java side replaced its composing span: delete the chars it
             * had us type for the old one */
            int n = atoi(item + 1);
            for (int i = 0; i < n; i++) {
                cui_input_key(app->ui, CUI_KEY_BACKSPACE, true, 0);
                cui_input_key(app->ui, CUI_KEY_BACKSPACE, false, 0);
            }
            /* a commit queued right after must wait for the next frame: the
             * editor consumes this frame's keys after it reads the text, so a
             * same-frame commit would land before the deletions ("aa" for "ab"
             * in the one-time-code input) */
            cui__android_held = true;
            cui__android_held_frame = app->ui->frame;
            free(item);
            return;
        } else if (*item == '\x03') {
            /* soft-keyboard key event (arrows, enter, non-text keys)
             * forwarded from CuiActivity.sendKeyEvent — these never reach
             * the native input queue. Normalization matches the hardware
             * key path: IME toolbar actions map onto Ctrl shortcuts. */
            int code = atoi(item + 1);
            int meta = 0;
            char *comma = strchr(item + 1, ',');
            if (comma) meta = atoi(comma + 1);
            switch (code) {
            case AKEYCODE_PASTE:    code = AKEYCODE_V; meta |= AMETA_CTRL_ON; break;
            case AKEYCODE_COPY:     code = AKEYCODE_C; meta |= AMETA_CTRL_ON; break;
            case AKEYCODE_CUT:      code = AKEYCODE_X; meta |= AMETA_CTRL_ON; break;
            default: break;
            }
            cui_key k = cui__android_key(code);
            if (k != CUI_KEY_NONE) {
                int mods = cui__android_mods(meta);
                cui_input_key(app->ui, k, true, mods);
                cui_input_key(app->ui, k, false, mods);
                /* the IME sends no release of the modifier itself: without this one
                 * Ctrl stays down after a Copy, and the text that follows is ignored */
                if (mods) cui_input_key(app->ui, CUI_KEY_NONE, false, 0);
                if (mods & ~CUI_MOD_SHIFT) {
                    cui__android_held = true;
                    cui__android_held_frame = app->ui->frame;
                    free(item);
                    return;
                }
            }
        } else if (*item == '\x05') {
            /* explicit-range delta from CuiActivity.sync(), Flutter setEditingState
             * shape: "<seq>,<start_cp>,<del_cp>:<base_cp>,<extent_cp>\t<utf8 insert>" —
             * seq is the IME-side delta number: applying it records it in the doc
             * snapshot, so Java can drop snapshots that predate its newest delta.
             * Replace the range and place the resulting caret in ONE atomic edit,
             * so the caret is never set by a later stale selection report.
             * The core holds ONE pending replacement (ui->ime.replace); a second
             * submitted before the editor consumed the first would overwrite it,
             * so leave this item queued for a later wait when one is still pending */
            if (app->ui->ime.replace.set) {
                cui__android_textq_push_front(item);
                return;
            }
            char *tab = strchr(item + 1, '\t');
            if (tab) {
                *tab = 0;
                char *range_colon = strchr(item + 1, ':');
                char *range_comma = strchr(item + 1, ',');
                int delta_seq = range_comma ? atoi(item + 1) : -1;
                char *rest_parse = range_comma ? range_comma + 1 : item + 1;
                char *range_del_comma = strchr(rest_parse, ',');
                int start = atoi(rest_parse);
                int del = range_del_comma ? atoi(range_del_comma + 1) : 0;
                int sel_base = -1, sel_ext = -1;
                if (range_colon) {
                    int b = atoi(range_colon + 1);
                    char *c2 = strchr(range_colon + 1, ',');
                    int e = c2 ? atoi(c2 + 1) : b;
                    sel_base = b;
                    sel_ext = e;
                }
                const char *ins = tab + 1;
                size_t ilen = strlen(ins);
                /* the core applies a pending edit through a 256-byte buffer, so a
                 * larger insert (paste, swipe-composed text) is chunked across
                 * frames: the first chunk carries the delete, later chunks append
                 * at the running caret; UTF-8 continuation bytes never split */
                if (ilen > 200) {
                    size_t cut = 200;
                    while (cut > 0 && ((unsigned char)ins[cut] & 0xC0) == 0x80) cut--;
                    int cps = 0;
                    for (size_t i = 0; i < cut; i++)
                        if (((unsigned char)ins[i] & 0xC0) != 0x80) cps++;
                    /* the chunk's selection is start + cps: reject an overflowing
                     * start before formatting it or queueing the remainder */
                    if (start > INT_MAX - cps) {
                        free(item);
                        return;
                    }
                    char *first = malloc(cut + 80);
                    if (first) {
                        snprintf(first, cut + 80, "\x05%d,%d,%d:%d,%d\t%.*s",
                                 delta_seq, start, del, start + cps, start + cps, (int)cut, ins);
                        /* the remainder is queued at the ACTUAL end of the
                         * inserted text the core reports after this chunk
                         * applies (ins_end_cp), so selection normalization,
                         * filtered characters or a rejected chunk cannot
                         * desync a precomputed offset. Only the LAST chunk
                         * applies the final selection. */
                        char *rest = strdup(ins + cut);
                        if (rest) {
                            cui__android_pending_rest.text = rest;
                            cui__android_pending_rest.delta_seq = delta_seq;
                            cui__android_pending_rest.sel_base = sel_base;
                            cui__android_pending_rest.sel_ext = sel_ext;
                            pthread_mutex_lock(&cui__android_doc.lock);
                            cui__android_pending_rest.field_gen = cui__android_field_gen;
                            pthread_mutex_unlock(&cui__android_doc.lock);
                        }
                        free(item);
                        /* apply the FIRST chunk this frame by re-parsing the bounded
                         * copy: ins points into the freed item */
                        item = first;
                        *strchr(item + 1, '\t') = 0;
                        char *colon = strchr(item + 1, ':');
                        char *seq_comma = strchr(item + 1, ',');
                        char *comma = strchr(seq_comma + 1, ',');
                        int start2 = atoi(seq_comma + 1);
                        int del2 = comma ? atoi(comma + 1) : 0;
                        int sb = -1, se = -1;
                        if (colon) {
                            sb = atoi(colon + 1);
                            char *c2 = strchr(colon + 1, ',');
                            se = c2 ? atoi(c2 + 1) : sb;
                        }
                        const char *first_ins = item + 1 + strlen(item + 1) + 1;
                        if (sb < 0) cui_input_replace(app->ui, start2, del2, first_ins);
                        else cui_input_replace_sel(app->ui, start2, del2, first_ins, sb, se);
                        free(item);
                        /* one pending replace is consumed this frame; the remainder
                         * waits for a later frame */
                        return;
                    }
                }
                if (sel_base < 0) cui_input_replace(app->ui, start, del, ins);
                else cui_input_replace_sel(app->ui, start, del, ins, sel_base, sel_ext);
                if (delta_seq >= 0) {
                    pthread_mutex_lock(&cui__android_doc.lock);
                    if (delta_seq > cui__android_doc.applied_seq) {
                        cui__android_doc.applied_seq = delta_seq;
                        /* the ack must reach Java even when the document ended up
                         * unchanged: its snapshot carries applied_seq, and a
                         * Java-side deltaSeq >= seq would drop every snapshot
                         * native takes until the ack is delivered */
                        cui__android_doc.changed = true;
                    }
                    pthread_mutex_unlock(&cui__android_doc.lock);
                }
                /* a replacement rewrites the field, so a queued selection report
                 * after it holds offsets from before the rewrite: the core clears
                 * the stale one when it accepts the replacement, so stop here and
                 * let it apply before anything later is drained */
                free(item);
                return;
            }
        } else if (*item == '\x07') {
            /* caret/selection report from the IME's setSelection override, applied
             * to the focused edit inside the next frame; key events no longer push
             * this (their delta carries the resulting caret above). Queue order keeps
             * semantics: a report queued before a replacement is cleared by the core
             * when it accepts the replacement; reports after it apply in order. */
            {
                int start = atoi(item + 1);
                char *comma = strchr(item + 1, ',');
                int end = comma ? atoi(comma + 1) : start;
                cui_input_selection(app->ui, start, end);
            }
        } else if (*item == '\x01') {
            /* committed text: strip the tag byte so a pasted or composed
             * string starting with a command byte is typed verbatim.
             * cui_input_text drops anything beyond the core's 256-byte
             * per-frame buffer, so a larger commit is chunked across
             * frames by the pending-text path above */
            const char *text = item + 1;
            size_t len = strlen(text);
            /* the frame's remaining capacity is CUMULATIVE: earlier input this
             * frame (a chunk of a long commit, a composing-span rewrite) has
             * already filled part of ui->text_in. A commit that does not fit is
             * RETAINED in order ahead of later input for the next frame, not
             * dropped by cui_input_text's silent overflow */
            size_t room = (size_t)(sizeof(app->ui->text_in) - 1) - app->ui->text_in_len;
            if (len > 200 || len > room) {
                /* the core drops a string that does not fit, so a commit that is
                 * too big is retained WHOLE (not fed in the same frame) and fed in
                 * chunks that each fit by the pending path above */
                free(cui__android_pending_text);
                cui__android_pending_text = strdup(text);
                cui__android_pending_off = 0;
                pthread_mutex_lock(&cui__android_doc.lock);
                cui__android_pending_text_gen = cui__android_field_gen;
                pthread_mutex_unlock(&cui__android_doc.lock);
                free(item);
                return;
            }
            cui_input_text(app->ui, text);
        } else if (*item) {
            /* legacy untranslated callers (native_app_glue synthesizers) */
            cui_input_text(app->ui, item);
        }
        free(item);
    }
}

/* JNI entry points for CuiActivity (org.cui.hello); default visibility so
 * the JVM can look them up by name */
void Java_org_cui_hello_CuiActivity_nativeKeyEvent(JNIEnv *env, jobject thiz, jint code, jint meta);

__attribute__((visibility("default")))
void Java_org_cui_hello_CuiActivity_nativeCommitText(JNIEnv *env, jobject thiz, jstring text) {
    if (!text) return;
    /* GetStringChars returns UTF-16; convert to standard UTF-8 ourselves —
     * GetStringUTFChars would give modified UTF-8 with 6-byte surrogate
     * encodings for emoji */
    char *utf8 = cui__android_utf16_to_utf8(env, text);
    if (utf8) {
        /* prefix so committed text can never collide with a command tag */
        char *tagged = malloc(strlen(utf8) + 2);
        /* cui_input_text leaves control characters out, so a line break (a
         * keyboard's Enter in the code editor) goes as the key */
        for (const char *line = utf8; tagged && line; ) {
            size_t n = strcspn(line, "\n");
            if (n) {
                tagged[0] = '\x01';
                memcpy(tagged + 1, line, n);
                tagged[n + 1] = 0;
                cui__android_textq_push(tagged);
            }
            line = line[n] ? line + n + 1 : NULL;
            if (line) Java_org_cui_hello_CuiActivity_nativeKeyEvent(env, thiz, AKEYCODE_ENTER, 0);
        }
        free(tagged);
        free(utf8);
    }
}

/* the Java side replaced its composing span: delete the n codepoints it
 * previously had us type (queued as a "\x02<n>" tag item) */
__attribute__((visibility("default")))
void Java_org_cui_hello_CuiActivity_nativeDeleteSpanCodepoints(JNIEnv *env, jobject thiz, jint n) {
    (void)env; (void)thiz;
    char tag[24];
    snprintf(tag, sizeof tag, "\x02%d", (int)(n > 0 ? n : 0));
    cui__android_textq_push(tag);
}

/* soft-keyboard key event (arrows, enter, non-text keys) from sendKeyEvent;
 * queued as a "\x03<code>,<meta>" tag item */
__attribute__((visibility("default")))
void Java_org_cui_hello_CuiActivity_nativeKeyEvent(JNIEnv *env, jobject thiz, jint code, jint meta) {
    (void)env; (void)thiz;
    char tag[24];
    snprintf(tag, sizeof tag, "\x03%d,%d", (int)code, (int)meta);
    cui__android_textq_push(tag);
}

/* lock-read-a-copy of the document snapshot for seeding the IME's Editable; returns the
 * document as a Java String (NULL when nothing is focused), sel[0]/sel[1] as code point
 * offsets, sel[2] as the highest applied IME delta seq and sel[3] as the password flag
 * (the document is a placeholder mirror). JNI entry, runs on the UI thread: nothing here
 * touches ui. The UTF-8 snapshot is converted to UTF-16 and NewString'd: NewStringUTF
 * expects modified UTF-8, where supplementary code points would be misread. */
__attribute__((visibility("default")))
jstring Java_org_cui_hello_CuiActivity_nativeGetDocument(JNIEnv *env, jobject thiz, jintArray sel) {
    (void)thiz;
    jstring js = NULL;
    jint out[4] = { 0, 0, 0, 0 };
    pthread_mutex_lock(&cui__android_doc.lock);
    bool valid = cui__android_doc.valid;
    if (valid) {
        const char *s = cui__android_doc.doc;
        size_t cap = strlen(s) + 1;
        jchar *u16 = malloc(cap * 2 * sizeof *u16);
        if (u16) {
            ssize_t n = cui__android_utf8_to_utf16(s, u16, (ssize_t)(cap * 2));
            if (n >= 0) {
                js = (*env)->NewString(env, u16, (jsize)n);
                out[0] = cui__android_doc.start_cp;
                out[1] = cui__android_doc.end_cp;
                out[2] = cui__android_doc.applied_seq;
                out[3] = cui__android_doc.password ? 1 : 0;
            }
            free(u16);
        }
    }
    pthread_mutex_unlock(&cui__android_doc.lock);
    if (valid && js && sel) (*env)->SetIntArrayRegion(env, sel, 0, 4, out);
    return js;
}

/* caret/selection report from the IME, code point offsets; fire-and-forget tag item */
__attribute__((visibility("default")))
void Java_org_cui_hello_CuiActivity_nativeSetSelection(JNIEnv *env, jobject thiz, jint start_cp, jint end_cp) {
    (void)env; (void)thiz;
    char tag[32];
    snprintf(tag, sizeof tag, "\x07%d,%d", (int)start_cp, (int)end_cp);
    cui__android_textq_push(tag);
}

/* explicit-range delta from CuiActivity.sync(), Flutter setEditingState shape: delete
 * del_cp code points at start_cp, insert utf8, then place the caret at base/extent (code
 * points, -1 = caret after the insert) IN THE SAME atomic edit; queued as the
 * "\x05<seq>,<start>,<del>:<base>,<extent>\t<utf8>" tag item */
__attribute__((visibility("default")))
void Java_org_cui_hello_CuiActivity_nativeReplaceRange(JNIEnv *env, jobject thiz, jint seq, jint start_cp, jint del_cp, jstring text, jint base_cp, jint extent_cp) {
    (void)thiz;
    /* NULL text (conversion failure) is a desync, not a deletion: nothing is
     * queued so the delete count cannot be applied against unknown content;
     * a converted EMPTY string is a deliberate deletion and queues normally */
    char *utf8 = text ? cui__android_utf16_to_utf8(env, text) : NULL;
    if (text && !utf8) return;   /* conversion failure: a desync, not a deletion */
    if (start_cp < 0 || del_cp < 0) { free(utf8); return; }
    size_t n = utf8 ? strlen(utf8) : 0;
    char *tag = malloc(72 + n);
    if (tag) {
        snprintf(tag, n + 72, "\x05%d,%d,%d:%d,%d\t%s", (int)seq, (int)start_cp, (int)del_cp,
                 (int)base_cp, (int)extent_cp, utf8 ? utf8 : "");
        cui__android_textq_push(tag);
        free(tag);
    }
    free(utf8);
}

/* The IME must be driven from the UI thread; CuiActivity.showKeyboard posts
 * there, and its CuiInputView is the text-editor view the IME connects to. */
static void cui__android_show_kb_reset(struct android_app *act) {
    JNIEnv *env = cui__android_jni(act);
    if (!env) return;
    jclass cls = (*env)->GetObjectClass(env, act->activity->clazz);
    jmethodID m = cls ? (*env)->GetMethodID(env, cls, "resetComposition", "()V") : NULL;
    if (m && !(*env)->ExceptionCheck(env))
        (*env)->CallVoidMethod(env, act->activity->clazz, m);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
}

static void cui__android_show_kb(struct android_app *act, bool show) {
    JNIEnv *env = cui__android_jni(act);
    if (!env) return;
    jclass cls = (*env)->GetObjectClass(env, act->activity->clazz);
    jmethodID m = cls ? (*env)->GetMethodID(env, cls, show ? "showKeyboard" : "hideKeyboard", "()V") : NULL;
    if (m && !(*env)->ExceptionCheck(env))
        (*env)->CallVoidMethod(env, act->activity->clazz, m);
    if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
    if (cls) (*env)->DeleteLocalRef(env, cls);
}

/* ---- lifecycle commands from the glue thread ---- */

static void cui__android_cmd(android_app *act, int32_t cmd) {
    cui_app *app = (cui_app *)act->userData;
    if (!app) return;
    cui__android *a = cui__a(app);
    switch (cmd) {
    case APP_CMD_INIT_WINDOW: {
        ANativeWindow *w = act->window;
        a->width = ANativeWindow_getWidth(w);
        a->height = ANativeWindow_getHeight(w);
        cui__android_window_origin(act);
        /* the software renderer produces BGRA/RGBA8888 pixels */
        ANativeWindow_setBuffersGeometry(w, a->width, a->height, WINDOW_FORMAT_RGBA_8888);
        /* rotation (or any surface loss): the EGL surface died in TERM_WINDOW
         * while the context lived on — recreate it at the new size here, on
         * this thread, before the next frame presents */
        if (a->egl_ctx && !a->egl_surf) {
            if (cui__plat_gl_create(app, a->vsync)) {
                a->width = ANativeWindow_getWidth(w);
                a->height = ANativeWindow_getHeight(w);
            } else {
                /* gl_create may have made the surface before eglMakeCurrent
                 * failed; leave it unset so the next INIT_WINDOW retries */
                a->egl_surf = EGL_NO_SURFACE;
            }
        }
        cui_request_redraw(app->ui);
        break;
    }
    case APP_CMD_TERM_WINDOW:
        if (a->egl_surf) {
            if (a->egl_ctx) eglMakeCurrent(a->egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroySurface(a->egl_dpy, a->egl_surf);
            a->egl_surf = EGL_NO_SURFACE;
        }
        break;
    case APP_CMD_WINDOW_RESIZED:
    case APP_CMD_CONFIG_CHANGED:
        cui__android_window_origin(act);
        break;
    case APP_CMD_GAINED_FOCUS:
        cui_input_focus(app->ui, true);
        /* the previous editor may still hold a composition: end it and
         * restart the IME so its composing text cannot reach the new one */
        cui__android_show_kb_reset(act);
        break;
    case APP_CMD_LOST_FOCUS: cui_input_focus(app->ui, false); break;
    case APP_CMD_DESTROY: app->running = false; break;
    default: break;
    }
}

static float cui__android_density(android_app *act) {
    AConfiguration *cfg = act->config;
    int dpi = cfg ? AConfiguration_getDensity(cfg) : 0;
    if (dpi <= 0) dpi = ACONFIGURATION_DENSITY_MEDIUM;
    float s = (float)dpi / 160.0f;
    const char *env = getenv("CUI_SCALE");
    if (env) { float e = (float)atof(env); if (e > 0.25f && e < 8) s = e; }
    if (s < 1.0f) s = 1.0f;
    return roundf(s * 4) / 4;
}

/* ---- input ---- */

static cui_key cui__android_key(int32_t code) {
    if (code >= AKEYCODE_A && code <= AKEYCODE_Z) return (cui_key)(CUI_KEY_A + (int)(code - AKEYCODE_A));
    if (code >= AKEYCODE_0 && code <= AKEYCODE_9) return (cui_key)(CUI_KEY_0 + (int)(code - AKEYCODE_0));
    if (code >= AKEYCODE_F1 && code <= AKEYCODE_F12) return (cui_key)(CUI_KEY_F1 + (int)(code - AKEYCODE_F1));
    switch (code) {
    case AKEYCODE_TAB: return CUI_KEY_TAB;
    case AKEYCODE_ENTER: return CUI_KEY_ENTER;
    case AKEYCODE_ESCAPE: return CUI_KEY_ESCAPE;
    case AKEYCODE_DEL: return CUI_KEY_BACKSPACE;
    case AKEYCODE_FORWARD_DEL: return CUI_KEY_DELETE;
    case AKEYCODE_SPACE: return CUI_KEY_SPACE;
    case AKEYCODE_DPAD_LEFT: return CUI_KEY_LEFT;
    case AKEYCODE_DPAD_RIGHT: return CUI_KEY_RIGHT;
    case AKEYCODE_DPAD_UP: return CUI_KEY_UP;
    case AKEYCODE_DPAD_DOWN: return CUI_KEY_DOWN;
    case AKEYCODE_MOVE_HOME: case AKEYCODE_NUMPAD_7: return CUI_KEY_HOME;
    case AKEYCODE_MOVE_END: case AKEYCODE_NUMPAD_1: return CUI_KEY_END;
    case AKEYCODE_PAGE_UP: return CUI_KEY_PAGE_UP;
    case AKEYCODE_PAGE_DOWN: return CUI_KEY_PAGE_DOWN;
    case AKEYCODE_MINUS: return CUI_KEY_MINUS;
    case AKEYCODE_EQUALS: return CUI_KEY_EQUAL;
    case AKEYCODE_COMMA: return CUI_KEY_COMMA;
    case AKEYCODE_PERIOD: return CUI_KEY_PERIOD;
    case AKEYCODE_SLASH: return CUI_KEY_SLASH;
    case AKEYCODE_LEFT_BRACKET: return CUI_KEY_LEFT_BRACKET;
    case AKEYCODE_RIGHT_BRACKET: return CUI_KEY_RIGHT_BRACKET;
    case AKEYCODE_SEMICOLON: return CUI_KEY_SEMICOLON;
    case AKEYCODE_APOSTROPHE: return CUI_KEY_APOSTROPHE;
    case AKEYCODE_BACKSLASH: return CUI_KEY_BACKSLASH;
    case AKEYCODE_GRAVE: return CUI_KEY_GRAVE;
    default: return CUI_KEY_NONE;
    }
}

static int cui__android_mods(int32_t meta) {
    int m = 0;
    if (meta & AMETA_SHIFT_ON) m |= CUI_MOD_SHIFT;
    if (meta & AMETA_CTRL_ON) m |= CUI_MOD_CTRL;
    if (meta & AMETA_ALT_ON) m |= CUI_MOD_ALT;
    if (meta & AMETA_META_ON) m |= CUI_MOD_SUPER;
    return m;
}

static bool cui__android_key_event(cui_app *app, AInputEvent *ev) {
    cui_ctx *ui = app->ui;
    int32_t action = AKeyEvent_getAction(ev);
    bool down = action == AKEY_EVENT_ACTION_DOWN;
    int32_t meta = AKeyEvent_getMetaState(ev);
    int32_t code = AKeyEvent_getKeyCode(ev);
    /* IME edit actions (clipboard toolbar paste/copy/cut) arrive as these
     * key codes; map them onto the textedit Ctrl shortcuts */
    switch (code) {
    case AKEYCODE_PASTE:    code = AKEYCODE_V; meta |= AMETA_CTRL_ON; break;
    case AKEYCODE_COPY:     code = AKEYCODE_C; meta |= AMETA_CTRL_ON; break;
    case AKEYCODE_CUT:      code = AKEYCODE_X; meta |= AMETA_CTRL_ON; break;
    default: break;
    }
    cui_key k = cui__android_key(code);
    int mods = cui__android_mods(meta);
    bool handled = false;
    char text[8] = "";
    /* CuiActivity's InputConnection delivers soft-keyboard text via JNI;
     * synthesizing it here too would double every character. Soft-keyboard
     * events that survive the bridge are only keys the bridge never sees
     * (enter, arrows, and DEL — after a commit Gboard sends backspace as a
     * key event instead of deleteSurroundingText). */
    bool soft_del = AKeyEvent_getFlags(ev) & AKEY_EVENT_FLAG_SOFT_KEYBOARD
        && (code == AKEYCODE_DEL || code == AKEYCODE_FORWARD_DEL);
    if (down && (!(AKeyEvent_getFlags(ev) & AKEY_EVENT_FLAG_SOFT_KEYBOARD) || soft_del)
             && code != AKEYCODE_PASTE && code != AKEYCODE_COPY
             && code != AKEYCODE_CUT && !(mods & CUI_MOD_CTRL)) {
        /* soft-keyboard text: the code point is not exposed by the C API,
         * ask the Java KeyEvent (also for mapped keys, for shifted symbols) */
        android_app *act = cui__a(app)->act;
        JNIEnv *env = cui__android_jni(act);
        if (env) {
            jclass kc = (*env)->FindClass(env, "android/view/KeyEvent");
            jmethodID ctor = kc ? (*env)->GetMethodID(env, kc, "<init>", "(JJIIIIII)V") : NULL;
            /* deviceId/scancode: getUnicodeChar must use the physical
             * keyboard's map, not VIRTUAL_KEYBOARD (German Shift+2 etc.) */
            jobject jke = (kc && ctor && !(*env)->ExceptionCheck(env)) ? (*env)->NewObject(env, kc, ctor,
                (jlong)AKeyEvent_getDownTime(ev), (jlong)AKeyEvent_getEventTime(ev),
                (jint)action, (jint)AKeyEvent_getKeyCode(ev),
                (jint)AKeyEvent_getRepeatCount(ev),
                (jint)meta,
                (jint)AInputEvent_getDeviceId(ev),
                (jint)AKeyEvent_getScanCode(ev)) : NULL;
            if (jke) {
                jmethodID unicode = (*env)->GetMethodID(env, kc, "getUnicodeChar", "(I)I");
                jint ch = (unicode && !(*env)->ExceptionCheck(env))
                    ? (*env)->CallIntMethod(env, jke, unicode, (jint)meta) : 0;
                if ((*env)->ExceptionCheck(env)) { (*env)->ExceptionClear(env); ch = 0; }
                if (ch > 0) {
                    int n = 0;
                    unsigned int c = (unsigned int)ch;
                    if (c < 0x80) text[n++] = (char)c;
                    else if (c < 0x800) { text[n++] = (char)(0xC0 | (c >> 6)); text[n++] = (char)(0x80 | (c & 0x3F)); }
                    else if (c < 0x10000) { text[n++] = (char)(0xE0 | (c >> 12)); text[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); text[n++] = (char)(0x80 | (c & 0x3F)); }
                    else { text[n++] = (char)(0xF0 | (c >> 18)); text[n++] = (char)(0x80 | ((c >> 12) & 0x3F)); text[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); text[n++] = (char)(0x80 | (c & 0x3F)); }
                    text[n] = 0;
                }
                (*env)->DeleteLocalRef(env, jke);
            }
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
            if (kc) (*env)->DeleteLocalRef(env, kc);
        }
    }
    if (k) {
        cui_input_key(ui, k, down, mods);
        handled = true;
    }
    if (down && text[0] && !(mods & CUI_MOD_CTRL)) {
        cui_input_text(ui, text);
        handled = true;
    }
    return handled;
}

static int32_t cui__android_win_xy[2];   /* last known window origin on screen */
static jmethodID cui__android_mid_win, cui__android_mid_dv, cui__android_mid_loc;

/* the NDK exposes no window origin; ask the activity over JNI so split-screen
 * or offset windows map raw screen coordinates locally. Method IDs are cached
 * (jmethodID survives class unload for the activity's lifetime) and this runs
 * only on APP_CMD_INIT_WINDOW / RESIZED / CONFIG_CHANGED, never per event. */
static void cui__android_window_origin(struct android_app *act) {
    if (!act) return;
    JNIEnv *env = cui__android_jni(act);
    if (!env) return;
    if (!cui__android_mid_win) {
        jclass act_cls = (*env)->GetObjectClass(env, act->activity->clazz);
        if (!act_cls) { if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env); return; }
        cui__android_mid_win = (*env)->GetMethodID(env, act_cls, "getWindow",
            "()Landroid/view/Window;");
        (*env)->DeleteLocalRef(env, act_cls);
    }
    if (!cui__android_mid_win) { if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env); return; }
    jobject win = (*env)->CallObjectMethod(env, act->activity->clazz, cui__android_mid_win);
    if (!win) { if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env); return; }
    if (!cui__android_mid_dv) {
        jclass win_cls = (*env)->GetObjectClass(env, win);
        if (win_cls) {
            cui__android_mid_dv = (*env)->GetMethodID(env, win_cls, "getDecorView",
                "()Landroid/view/View;");
            (*env)->DeleteLocalRef(env, win_cls);
        }
    }
    if (!cui__android_mid_dv) { if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env); (*env)->DeleteLocalRef(env, win); return; }
    jobject dv = (*env)->CallObjectMethod(env, win, cui__android_mid_dv);
    if (!dv) { if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env); (*env)->DeleteLocalRef(env, win); return; }
    if (!cui__android_mid_loc) {
        jclass dv_cls = (*env)->GetObjectClass(env, dv);
        if (dv_cls) {
            cui__android_mid_loc = (*env)->GetMethodID(env, dv_cls, "getLocationOnScreen", "([I)V");
            (*env)->DeleteLocalRef(env, dv_cls);
        }
    }
    if (cui__android_mid_loc) {
        jintArray arr = (*env)->NewIntArray(env, 2);
        if (arr) {
            (*env)->CallVoidMethod(env, dv, cui__android_mid_loc, arr);
            if (!(*env)->ExceptionCheck(env)) {
                jint *p = (*env)->GetIntArrayElements(env, arr, NULL);
                if (p) {
                    jint nx[2] = { p[0], p[1] };
                    (*env)->ReleaseIntArrayElements(env, arr, p, JNI_ABORT);
                    /* cache only after both coordinates read successfully: a
                     * failed getLocationOnScreen keeps the previous origin */
                    cui__android_win_xy[0] = nx[0];
                    cui__android_win_xy[1] = nx[1];
                }
            } else {
                (*env)->ExceptionClear(env);
            }
            (*env)->DeleteLocalRef(env, arr);
        }
    } else if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
    }
    (*env)->DeleteLocalRef(env, dv);
    (*env)->DeleteLocalRef(env, win);
}

static void cui__android_motion_event(cui_app *app, AInputEvent *ev) {
    cui__android *a = cui__a(app);
    cui_ctx *ui = app->ui;
    float s = a->scale;
    int32_t action = AMotionEvent_getAction(ev);
    int ptr_index = (action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    size_t ptr_id = AMotionEvent_getPointerId(ev, ptr_index);
    /* IME show/hide resizes the window (adjustResize) and the input system
     * remaps queued events into the NEW size, so mid-gesture coordinates are
     * off by the keyboard height. If a gesture is down and the window size it
     * started in no longer matches, drop everything after the down: release
     * the button at the down position and swallow the rest of the gesture. */
    if (a->has_pointer) {
        int w = a->act->window ? ANativeWindow_getWidth(a->act->window) : a->ges_w;
        int h = a->act->window ? ANativeWindow_getHeight(a->act->window) : a->ges_h;
        if (w != a->ges_w || h != a->ges_h) {
            uint32_t base = action & AMOTION_EVENT_ACTION_MASK;
            /* CANCEL must pass through even after the resize: it is the only
             * path that ends a gesture the input system abandons. The tracked
             * finger's POINTER_UP is its real lift and goes to the tracked-ID
             * check below; another finger's is swallowed here */
            if (base != AMOTION_EVENT_ACTION_UP && base != AMOTION_EVENT_ACTION_CANCEL) {
                if (base == AMOTION_EVENT_ACTION_POINTER_UP && (int)ptr_id == a->tracked_id) { /* fall through */ }
                else return;
            }
            if (base == AMOTION_EVENT_ACTION_POINTER_UP) {
                cui_input_mouse_move(ui, a->down_x / s, a->down_y / s);
                cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
                a->has_pointer = false;
                a->tracked_id = -1;
                return;
            }
            /* a cancelled gesture clicks nothing, as below */
            if (base == AMOTION_EVENT_ACTION_CANCEL) cui_input_mouse_leave(ui);
            else cui_input_mouse_move(ui, a->down_x / s, a->down_y / s);
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
            a->has_pointer = false;
            a->tracked_id = -1;
            return;
        }
    }
    /* track the pointer that went down first so a second finger cannot
     * hijack the mouse position while it is on the screen */
    int idx = 0;
    switch (action & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN:
        a->tracked_id = (int)ptr_id;
        break;
    case AMOTION_EVENT_ACTION_POINTER_UP:
        /* only the tracked finger's lift ends the mouse press: another
         * finger's POINTER_UP must not release it */
        if ((int)ptr_id == a->tracked_id) {
            cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
            a->has_pointer = false;
            a->tracked_id = -1;
        }
        return;
    case AMOTION_EVENT_ACTION_POINTER_DOWN:
        return;   /* the tracked pointer keeps owning the mouse */
    default: break;
    }
    for (size_t i = 0, n = AMotionEvent_getPointerCount(ev); i < n; i++) {
        if ((int)AMotionEvent_getPointerId(ev, i) == a->tracked_id) { idx = (int)i; break; }
    }
    /* window-relative X/Y are unreliable on this device: the input
     * dispatcher caches the frame from when the IME was open and keeps
     * remapping taps by the keyboard height long after it closed. Raw
     * screen coordinates bypass that remap, so they are used everywhere
     * and made window-relative by subtracting the origin — which is
     * refreshed on APP_CMD_INIT_WINDOW / RESIZED / CONFIG_CHANGED, so
     * split-screen, freeform and pop-up windows map correctly too. */
    int raw_idx = idx;
    /* per-pointer raw coordinates are used by their matched index: some devices
     * legitimately report X==0 (finger at the screen's left edge), which must
     * not switch to pointer 0's coordinates */
    float x = (AMotionEvent_getRawX(ev, raw_idx) - (float)cui__android_win_xy[0]) / s;
    float y = (AMotionEvent_getRawY(ev, raw_idx) - (float)cui__android_win_xy[1]) / s;
    switch (action & AMOTION_EVENT_ACTION_MASK) {
    case AMOTION_EVENT_ACTION_DOWN:
        if (a->act->window) {
            a->ges_w = ANativeWindow_getWidth(a->act->window);
            a->ges_h = ANativeWindow_getHeight(a->act->window);
        }
        a->down_x = (int)(x * s);
        a->down_y = (int)(y * s);
        cui_input_mouse_move(ui, x, y);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, true);
        a->has_pointer = true;
        break;
    case AMOTION_EVENT_ACTION_MOVE:
        if (a->has_pointer) cui_input_mouse_move(ui, x, y);
        break;
    case AMOTION_EVENT_ACTION_UP:
        cui_input_mouse_move(ui, x, y);
        cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false);
        a->has_pointer = false;
        a->tracked_id = -1;
        break;
    case AMOTION_EVENT_ACTION_CANCEL:
        /* the system took the gesture: the finger is nowhere, so nothing is clicked */
        if (a->has_pointer) { cui_input_mouse_leave(ui); cui_input_mouse_button(ui, CUI_MOUSE_LEFT, false); }
        a->has_pointer = false;
        a->tracked_id = -1;
        break;
    default: break;
    }
}

static int32_t cui__android_input(android_app *act, AInputEvent *ev) {
    cui_app *app = (cui_app *)act->userData;
    if (!app) return 0;
    switch (AInputEvent_getType(ev)) {
    case AINPUT_EVENT_TYPE_MOTION:
        cui__android_motion_event(app, ev);
        return 1;
    case AINPUT_EVENT_TYPE_KEY:
        return cui__android_key_event(app, ev) ? 1 : 0;
    default: return 0;
    }
}

/* ---- EGL ---- */

static EGLConfig cui__android_pick_config(EGLDisplay dpy) {
    const EGLint attrs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE,
    };
    EGLConfig cfg = NULL;
    EGLint n = 0;
    if (!eglChooseConfig(dpy, attrs, &cfg, 1, &n) || n < 1) return NULL;
    return cfg;
}

void *cui__plat_gl_proc(const char *name) { return eglGetProcAddress(name); }

bool cui__plat_gl_create(cui_app *app, bool vsync) {
    cui__android *a = cui__a(app);
    android_app *act = a->act;
    if (!act->window || a->egl_dpy == EGL_NO_DISPLAY) return false;
    a->vsync = vsync;
    if (a->egl_ctx) {
        /* surface recreated after the window came back; context is kept */
        if (a->egl_surf) eglDestroySurface(a->egl_dpy, a->egl_surf);
        a->egl_surf = eglCreateWindowSurface(a->egl_dpy, a->egl_cfg, act->window, NULL);
        if (a->egl_surf == EGL_NO_SURFACE) return false;
        if (!eglMakeCurrent(a->egl_dpy, a->egl_surf, a->egl_surf, a->egl_ctx)) {
            eglDestroySurface(a->egl_dpy, a->egl_surf);
            a->egl_surf = EGL_NO_SURFACE;
            return false;
        }
        eglSwapInterval(a->egl_dpy, vsync ? 1 : 0);
        return true;
    }
    a->egl_cfg = cui__android_pick_config(a->egl_dpy);
    if (!a->egl_cfg) return false;
    static const EGLint attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    a->egl_ctx = eglCreateContext(a->egl_dpy, a->egl_cfg, EGL_NO_CONTEXT, attrs);
    if (a->egl_ctx == EGL_NO_CONTEXT) return false;
    a->egl_surf = eglCreateWindowSurface(a->egl_dpy, a->egl_cfg, act->window, NULL);
    if (a->egl_surf == EGL_NO_SURFACE) { eglDestroyContext(a->egl_dpy, a->egl_ctx); a->egl_ctx = EGL_NO_CONTEXT; return false; }
    if (!eglMakeCurrent(a->egl_dpy, a->egl_surf, a->egl_surf, a->egl_ctx)) {
        eglDestroySurface(a->egl_dpy, a->egl_surf); a->egl_surf = EGL_NO_SURFACE;
        eglDestroyContext(a->egl_dpy, a->egl_ctx); a->egl_ctx = EGL_NO_CONTEXT;
        return false;
    }
    eglSwapInterval(a->egl_dpy, vsync ? 1 : 0);
    return true;
}

void cui__plat_gl_release(cui_app *app) {
    cui__android *a = cui__a(app);
    if (a->egl_surf) { eglDestroySurface(a->egl_dpy, a->egl_surf); a->egl_surf = EGL_NO_SURFACE; }
    if (a->egl_ctx) { eglMakeCurrent(a->egl_dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroyContext(a->egl_dpy, a->egl_ctx); a->egl_ctx = EGL_NO_CONTEXT; }
}

void cui__plat_gl_swap(cui_app *app) {
    cui__android *a = cui__a(app);
    if (a->egl_surf) eglSwapBuffers(a->egl_dpy, a->egl_surf);
}

/* ---- software presentation: copy into the window's buffer ---- */

static void cui__android_blit(cui_app *app, const void *bgra, int w, int h, int stride, int px, int py, int pw, int ph) {
    ANativeWindow_Buffer buf;
    if (!app || !cui__a(app)->act || !cui__a(app)->act->window) return;
    if (ANativeWindow_lock(cui__a(app)->act->window, &buf, NULL) != 0) return;
    if (buf.format == WINDOW_FORMAT_RGBA_8888) {
        uint8_t *dst = (uint8_t *)buf.bits;
        const uint8_t *src = (const uint8_t *)bgra;
        int cw = pw < buf.width - px ? pw : buf.width - px;
        int ch = ph < buf.height - py ? ph : buf.height - py;
        if (cw > 0 && ch > 0) {
            if (px == 0 && cw == w && buf.stride == w && stride == w * 4) {
                /* full rows: the software renderer's BGRA has to become the
                 * window's RGBA, so bytes cannot just be copied */
                for (int y = 0; y < ch; y++) {
                    const uint8_t *s = src + (size_t)(py + y) * stride;
                    uint8_t *d = dst + (size_t)(py + y) * buf.stride * 4;
                    for (int x4 = 0; x4 < cw * 4; x4 += 4) {
                        d[x4] = s[x4 + 2]; d[x4 + 1] = s[x4 + 1]; d[x4 + 2] = s[x4]; d[x4 + 3] = s[x4 + 3];
                    }
                }
            } else {
                for (int y = 0; y < ch; y++) {
                    const uint8_t *s = src + (size_t)(py + y) * stride + (size_t)px * 4;
                    uint8_t *d = dst + (size_t)(py + y) * buf.stride * 4 + (size_t)px * 4;
                    for (int x4 = 0; x4 < cw * 4; x4 += 4) {
                        d[x4] = s[x4 + 2]; d[x4 + 1] = s[x4 + 1]; d[x4 + 2] = s[x4]; d[x4 + 3] = s[x4 + 3];
                    }
                }
            }
        }
    }
    ANativeWindow_unlockAndPost(cui__a(app)->act->window);
}

void cui__plat_present(cui_app *app, const void *bgra, int w, int h, int stride) {
    cui__android_blit(app, bgra, w, h, stride, 0, 0, w, h);
}

bool cui__plat_present_part(cui_app *app, const void *bgra, int w, int h, int stride, int px, int py, int pw, int ph) {
    cui__android_blit(app, bgra, w, h, stride, px, py, pw, ph);
    return true;
}

/* ---- init / shutdown ---- */

bool cui__plat_init(cui_app *app) {
    if (!cui__android_activity) return false;
    cui__android *a = calloc(1, sizeof *a);
    if (!a) return false;
    app->plat = a;
    a->act = cui__android_activity;
    a->act->userData = app;
    a->act->onAppCmd = cui__android_cmd;
    a->act->onInputEvent = cui__android_input;
    a->tracked_id = -1;
    a->scale = cui__android_density(a->act);
    a->egl_dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (a->egl_dpy != EGL_NO_DISPLAY && eglInitialize(a->egl_dpy, NULL, NULL)) {
        eglBindAPI(EGL_OPENGL_ES_API);
    } else {
        a->egl_dpy = EGL_NO_DISPLAY;
    }
    cui_platform_iface pi;
    memset(&pi, 0, sizeof pi);
    pi.user = app;
    pi.set_clipboard = cui__android_set_clipboard;
    pi.get_clipboard = cui__android_get_clipboard;
    pi.set_edit_doc = cui__android_doc_publish;
    pi.set_text_input_rect = cui__android_text_rect_hook;
    cui_set_platform(app->ui, &pi);
    /* block until the surface exists so the first frame has a size */
    int events = 0;
    struct android_poll_source *src = NULL;
    while (!a->act->destroyRequested && a->act->window == NULL) {
        if (ALooper_pollOnce(-1, NULL, &events, (void **)&src) >= 0 && src)
            src->process(a->act, src);
    }
    if (a->act->destroyRequested) { app->plat = NULL; free(a); return false; }
    a->width = ANativeWindow_getWidth(a->act->window);
    a->height = ANativeWindow_getHeight(a->act->window);
    return true;
}

void cui__plat_show(cui_app *app) { (void)app; }
void cui__plat_set_title(cui_app *app, const char *title) { (void)app; (void)title; }
void cui__plat_set_size(cui_app *app, int w, int h) { (void)app; (void)w; (void)h; }
void *cui__plat_native(cui_app *app) { return (void *)cui__a(app)->act->window; }
void *cui__plat_native_display(cui_app *app) { (void)app; return NULL; }

void cui__plat_shutdown(cui_app *app) {
    cui__android *a = cui__a(app);
    if (!a) return;
    cui__plat_gl_release(app);
    if (a->egl_dpy != EGL_NO_DISPLAY) eglTerminate(a->egl_dpy);
    free(a);
    app->plat = NULL;
}

double cui__plat_refresh_hz(cui_app *app) {
    (void)app;
    return 0;   /* EGL does not expose it; the app loop paces by the clock */
}

/* one fullscreen window: no window management, nothing to change or report */
void cui__plat_maximize(cui_app *app) { (void)app; }
void cui__plat_minimize(cui_app *app) { (void)app; }
void cui__plat_restore(cui_app *app) { (void)app; }
void cui__plat_set_fullscreen(cui_app *app, bool on) { (void)app; (void)on; }
bool cui__plat_is_fullscreen(cui_app *app) { (void)app; return false; }
void cui__plat_set_position(cui_app *app, int x, int y) { (void)app; (void)x; (void)y; }

cui_window_state cui__plat_window_state(cui_app *app) {
    (void)app;
    return CUI_WINDOW_NORMAL;
}

void cui__plat_placement(cui_app *app, cui_window_placement *out) {
    cui__android *a = cui__a(app);
    out->x = 0;
    out->y = 0;
    out->width = (int)((float)a->width / a->scale + 0.5f);
    out->height = (int)((float)a->height / a->scale + 0.5f);
    out->state = CUI_WINDOW_NORMAL;
    out->has_position = false;
}

void cui__plat_metrics(cui_app *app, float *w, float *h, float *scale, int *fb_w, int *fb_h) {
    cui__android *a = cui__a(app);
    ANativeWindow *win = a->act->window;
    if (win) {
        a->width = ANativeWindow_getWidth(win);
        a->height = ANativeWindow_getHeight(win);
    }
    *scale = a->scale;
    *fb_w = a->width; *fb_h = a->height;
    *w = (float)a->width / a->scale;
    *h = (float)a->height / a->scale;
}

void cui__plat_wake(cui_app *app) { ALooper_wake(cui__a(app)->act->looper); }

void cui__plat_wait(cui_app *app, double timeout) {
    cui__android *a = cui__a(app);
    /* show/hide the soft keyboard when a text edit gains or loses focus; the
     * latch avoids spamming the IME every frame */
    bool wants = cui_wants_keyboard(app->ui);
    if (wants && !a->kb_shown) {
        a->kb_shown = true;
        cui__android_show_kb(a->act, true);
    } else if (!wants && a->kb_shown) {
        a->kb_shown = false;
        cui__android_show_kb(a->act, false);
    }
    int events = 0;
    struct android_poll_source *src = NULL;
    int ms = timeout < 0 ? -1 : (int)(timeout * 1000);
    int r = ALooper_pollOnce(ms, NULL, &events, (void **)&src);
    if (r >= 0 && src) src->process(a->act, src);
    cui__android_textq_drain(app);
    /* a queued replacement is only consumed when the editor applies
     * ui->ime.replace inside a frame; the wait path can run several times
     * before that happens, so never submit another replacement while one is
     * still pending — it would overwrite the first in the one-slot buffer.
     * A queued selection report ("\x07") updates the snapshot's caret inside the
     * next frame (cui_begin_frame applies it to ui->ime.select): pushing the
     * document before it is applied would carry the OLD selection and drag the
     * IME's caret back for a frame */
    if (!app->ui->ime.replace.set && !app->ui->ime.select.set)
        cui__android_push_editing_state(a->act);
    if (a->act->destroyRequested) app->running = false;
}

/* The glue thread runs android_main; the app's own main() (which calls
 * cui_app_run and owns the poll loop from there) takes over on that thread. */
int main(int argc, char **argv);

void android_main(struct android_app *state) {
    cui__android_activity = state;
    main(0, NULL);
}

void cui__plat_hide(cui_app *app) { (void)app; }
void cui__plat_activate(cui_app *app) { (void)app; }
void cui__plat_zoom_changed(cui_app *app) { (void)app; }

#include "cui_plat_none.h"   /* no title bar of the app's, text only on the clipboard */
