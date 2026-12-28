package org.cui.hello;

import android.app.NativeActivity;
import android.content.Context;
import android.os.Bundle;
import android.text.Editable;
import android.text.Selection;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.CursorAnchorInfo;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.ExtractedText;
import android.view.inputmethod.ExtractedTextRequest;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

/* BuildConfig.LIB_NAME is the AGP-generated native library name; it matches
 * what the CMake build packaged for this app and must equal the
 * android.app.lib_name meta-data / manifest placeholder. */

/* NativeActivity's input queue never sees IME commitText, which is how soft
 * keyboards (swipe typing in particular) deliver text, and the decor view the
 * native code shows the IME on is not a text editor, so the IME has nothing
 * to connect to. CuiInputView is a 1x1 invisible text-editor view the IME can
 * bind to; its InputConnection forwards IME edits to the native backend over
 * JNI.
 *
 * Flutter's model (InputConnectionAdaptor / TextInputPlugin): while a
 * connection is live the Editable handed to the IME is the IME-side source of
 * truth. The IME edits it through BaseInputConnection (fullEditor=true keeps a
 * real document it can read back and re-span), and every change forwards to
 * native as one range replace. Native writes INTO the Editable only for
 * genuine native-side changes (arrows, taps, native paste), as a one-shot
 * setEditingState that skips when the content already matches — a blind
 * rewrite is a foreign edit from the IME's perspective and resets its
 * insertion point (the text jumped to the start; the preview desynced). */
public class CuiActivity extends NativeActivity {

    static {
        System.loadLibrary(BuildConfig.LIB_NAME);
    }

    private View input;
    /* read on the glue thread (setEditingState), written on the UI thread */
    private volatile InputConnection ic;
    /* native pushes that arrived before the IME created the connection: the first
     * push after a focus change carries the whole document, and dropping it leaves
     * the Editable empty (the IME sees no existing text and its caret sits at 0).
     * TextInputPlugin queues the state the same way (mRestartInputPending). */
    private String pendingPushDoc;
    private int pendingPushSelA, pendingPushSelB, pendingPushSeq;
    /* the focused field's kind, from the last document snapshot: a password field
     * gets TYPE_TEXT_VARIATION_PASSWORD (no suggestions, no personalized learning)
     * and a placeholder document (one bullet per code point); changing the kind
     * restarts the input so the IME re-reads inputType */
    private boolean passwordField = false;
    /* no document is being mirrored: the focused component is not a text field, and
     * IME edits go through as plain commits and key events (they land in
     * ui->text_in, which every component reads), not range replaces */
    private boolean mirrorActive = false;
    /* code points the connection had native type for the active composing span in
     * event mode: backspacing past the span start deletes committed text */
    private int composingCp = 0;
    /* the text of that span, so a new span is compared with what was typed: only the
     * code points both share at the start are kept */
    private String composingText = "";
    /* number of the last IME delta forwarded to native; each delta numbers itself and
     * native echoes the highest applied number in its document snapshots, so a
     * snapshot taken before a queued delta applied (older number) is dropped
     * instead of overwriting the Editable */
    private int deltaSeq = 0;

    private class CuiInputView extends View {
        CuiInputView(Context c) { super(c); }

        @Override
        public boolean onCheckIsTextEditor() { return true; }

        @Override
        public InputConnection onCreateInputConnection(EditorInfo outAttrs) {
            /* the kind comes from the snapshot the core published last frame; read it
             * BEFORE building the connection so inputType is right on creation */
            passwordField = nativePasswordField();
            outAttrs.inputType = passwordField
                ? android.text.InputType.TYPE_CLASS_TEXT
                  | android.text.InputType.TYPE_TEXT_VARIATION_PASSWORD
                : android.text.InputType.TYPE_CLASS_TEXT;
            if (passwordField)
                outAttrs.imeOptions |= EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING;
            outAttrs.imeOptions |= EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_ACTION_NONE;
            /* fullEditor=true: super keeps a real Editable document the IME reads back
             * through getTextBeforeCursor and edits through setComposingRegion (how
             * Gboard corrects a slide-typed word after the space). */
            final CuiConnection conn = new CuiConnection(this, true);
            ic = conn;
            conn.seedFromNative();
            /* apply a native push that arrived while no connection existed yet */
            if (pendingPushDoc != null) {
                conn.setEditingState(pendingPushDoc, pendingPushSelA, pendingPushSelB, pendingPushSeq);
                pendingPushDoc = null;
            }
            /* the IME's first internal caret comes from here; without it connects at 0
             * (Flutter: createInputConnection sets initialSelStart/End from mEditable) */
            Editable buf = conn.getEditable();
            outAttrs.initialSelStart = buf == null ? 0 : Selection.getSelectionStart(buf);
            outAttrs.initialSelEnd = buf == null ? 0 : Selection.getSelectionEnd(buf);
            return conn;
        }
    }

    /* The connection keeps the Editable and forwards changes to native; named so the
     * activity can push native-side state into it (setEditingState) and feed the
     * caret rect for CursorAnchorInfo. */
    private class CuiConnection extends BaseInputConnection {
        String lastDoc = "";
        int lastSelStart = 0, lastSelEnd = 0;
        private int batchDepth = 0;              /* suppress per-step notifications inside a batch */
        private boolean monitorCursor = false;
        private String pendingDoc;               /* native state deferred while the IME composes */
        private int pendingSelStartCp, pendingSelEndCp, pendingSeq;
        /* bumped on every IME-side edit; a state snapshot posted from native is
         * dropped if the generation moved since it was captured, so an older
         * snapshot can never overwrite text the IME just edited */
        private int editGen = 0;
        private int extractToken = -1;           /* getExtractedText monitor token, like Flutter's mExtractRequest */
        /* caret rect in view-local px, fed by the native backend's set_text_input_rect
         * each frame (the IME's magnifier / preview window position) */
        float caretX, caretY, caretW, caretH;

        CuiConnection(View v, boolean fullEditor) { super(v, fullEditor); }

        /* ---- helpers ---- */

        /* number of code points in s[from, to) — UTF-16 length minus surrogate pairs,
         * so indices sent to native are code point offsets */
        private int cpCount(String s, int from, int to) {
            int n = 0;
            for (int i = from; i < to; i++)
                if (!Character.isLowSurrogate(s.charAt(i))) n++;
            return n;
        }

        /* code point index -> UTF-16 index: a BMP character is one unit, a
         * surrogate pair is two, and cp past the end clamps to length() */
        private int cpToUtf16(String s, int cp) {
            int units = 0, seen = 0, n = s.length();
            while (seen < cp && units < n) {
                if (!Character.isLowSurrogate(s.charAt(units))) seen++;
                if (Character.isHighSurrogate(s.charAt(units)) && units + 1 < n
                        && Character.isLowSurrogate(s.charAt(units + 1)))
                    units++;
                units++;
            }
            return units;
        }

        /* expand index i outward to a code point boundary (never the middle of
         * a surrogate pair): step right past a low surrogate, left off a high */
        private int atBoundary(String s, int i, boolean right) {
            int n = s.length();
            if (i <= 0) return 0;
            if (i >= n) return n;
            if (right && Character.isLowSurrogate(s.charAt(i))) return i + 1;
            if (!right && Character.isHighSurrogate(s.charAt(i - 1))) return i - 1;
            return i;
        }

        /* ---- the change listener (Flutter's didChangeEditingState) ----
         * Fires for every IME edit on the Editable and on caret moves: forwards the
         * diff to native and reports the selection — with the composing span — to the
         * IME manager. Runs on the UI thread. */
        private void didChangeEditingState(boolean textChanged) {
            Editable buf = getEditable();
            if (buf == null || batchDepth > 0) return;
            String doc = buf.toString();
            int a = Selection.getSelectionStart(buf);
            int b = Selection.getSelectionEnd(buf);
            if (a < 0) a = lastSelStart;
            if (b < 0) b = lastSelEnd;
            int compS = getComposingSpanStart(buf), compE = getComposingSpanEnd(buf);
            if (compS < 0 || compE <= compS) compS = compE = -1;
            if (textChanged && !doc.equals(lastDoc)) {
                /* a material local edit: any deferred snapshot is stale against the
                 * new document and must not overwrite it */
                editGen++;
                pendingDoc = null;
                int p = 0, max = Math.min(lastDoc.length(), doc.length());
                while (p < max && lastDoc.charAt(p) == doc.charAt(p)) p++;
                /* in a password field every character reads as a bullet, so the
                 * common-prefix scan runs past the real edit; the new selection
                 * start caps it so the diff reports the edit that happened */
                p = Math.min(p, Math.min(a, b));
                /* step LEFT off a high surrogate: the first differing code unit is
                 * often the second unit of a pair, and the pair must stay whole in
                 * the deleted/inserted ranges (ordinary boundaries stay put) */
                p = atBoundary(doc, p, false);
                int sOld = lastDoc.length(), sNew = doc.length();
                while (sOld > p && sNew > p && lastDoc.charAt(sOld - 1) == doc.charAt(sNew - 1)) { sOld--; sNew--; }
                /* sOld/sNew can sit AT length() here (insertion-only diff): the
                 * boundary check must not index past the string */
                while (sOld > p && sNew > p
                        && (sOld < lastDoc.length() && Character.isLowSurrogate(lastDoc.charAt(sOld))
                            || sNew < doc.length() && Character.isLowSurrogate(doc.charAt(sNew))
                            || Character.isHighSurrogate(lastDoc.charAt(sOld - 1))
                            || Character.isHighSurrogate(doc.charAt(sNew - 1)))) { sOld--; sNew--; }
                String ins = doc.substring(p, sNew);
                int selA = cpCount(doc, 0, a), selB = cpCount(doc, 0, b);
                int seq = ++deltaSeq;
                nativeReplaceRange(seq, cpCount(lastDoc, 0, p), cpCount(lastDoc, p, sOld),
                                   ins, selA, selB);
                lastDoc = doc;
            }
            lastSelStart = a; lastSelEnd = b;
            /* Flutter's watcher: report the selection always, composing range included,
             * so the IME's suggestion strip, preview and insertion point follow */
            InputMethodManager imm = (InputMethodManager) input.getContext()
                    .getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) {
                imm.updateSelection(input, a, b, compS, compE);
                if (extractToken >= 0) sendExtractedText(imm);
                if (monitorCursor) sendCursorAnchorInfo();
            }
        }

        /* event mode: a backspace removed the last code point of the composing span */
        private void dropComposingTail() {
            composingCp--;
            int n = composingText.length();
            composingText = n > 0 ? composingText.substring(0, composingText.offsetByCodePoints(n, -1)) : "";
        }

        /* ---- seed: one-shot load of the native document on connection create ---- */

        void seedFromNative() {
            Editable buf = getEditable();
            if (buf == null) return;
            int[] sel = new int[4];
            String doc = nativeGetDocument(sel);
            /* no document this frame: the focused component is not a text field
             * (code editor, one-time code, shortcut recorder). The connection falls
             * back to event mode — commits and key events reach ui->text_in —
             * instead of range replaces that only cui__edit_logic applies. */
            mirrorActive = doc != null;
            composingCp = 0;
            composingText = "";
            if (doc == null) { lastDoc = ""; return; }
            buf.clear();
            buf.append(doc);
            lastDoc = doc;
            /* the seeded snapshot is native's truth: it already reflects every
             * delta applied before the seed */
            deltaSeq = Math.max(deltaSeq, sel[2]);
            passwordField = sel[3] != 0;
            int n = doc.length();
            /* base/extent keep their order (an anchored selection stays anchored);
             * each end clamps independently past the document end */
            int a = Math.max(0, Math.min(cpToUtf16(doc, sel[0]), n));
            int b = Math.max(0, Math.min(cpToUtf16(doc, sel[1]), n));
            Selection.setSelection(buf, a, b);
            lastSelStart = a; lastSelEnd = b;
            /* the forwarded state IS the snapshot: no echo */
        }

        /* ---- native -> Java: one-shot setEditingState (Flutter's
         * setTextInputEditingState) ----
         * Called from JNI when NATIVE state changed (taps, native paste, or the core's
         * own edits that had no IME-side action). Skips the text write when the content
         * already matches the Editable (an echo of an edit that originated here), and
         * always reports the caret: a native-only caret move must
         * move the IME's insertion point, or its preview and the next key stay at the
         * old position. */
        void setEditingState(final String text, final int selStartCp, final int selEndCp) {
            setEditingState(text, selStartCp, selEndCp, -1);
        }

        /* seq: the highest IME delta native had applied when the snapshot was taken
         * (-1: no number — apply unconditionally). A snapshot older than the last
         * delta forwarded here predates text the IME already sent and is dropped. */
        void setEditingState(final String text, final int selStartCp, final int selEndCp,
                             final int seq) {
            input.post(new Runnable() { @Override public void run() {
                /* checked HERE, on the UI thread: deltaSeq is only ever advanced by
                 * edits made on this thread, so a decision on the glue thread races
                 * them and can drop a snapshot that is not actually older */
                if (seq >= 0 && seq < deltaSeq) return;
                Editable buf = getEditable();
                if (buf == null) return;
                int carriedCompose = 0;
                if (text != null && !mirrorActive) {
                    /* the connection was seeded while the field had no document
                     * (it was not a text field yet, or the first push had not
                     * arrived): a document now means mirror mode, so later edits
                     * are range replaces instead of blind commits. An event-mode
                     * composition already typed its text into the field, so it is
                     * carried over as a composing span (below): a later commit
                     * replaces it and finishComposingText keeps it, instead of
                     * the text being deleted or appended to */
                    carriedCompose = composingCp;
                    composingCp = 0;
                    composingText = "";
                    mirrorActive = true;
                }
                String doc = text == null ? "" : text;
                if (!doc.equals(buf.toString())) {
                    /* never rewrite while the IME is composing: a foreign edit of the
                     * document resets the IME's insertion point (Flutter defers
                     * framework→platform sync out of an active composition) */
                    int cs = getComposingSpanStart(buf), ce = getComposingSpanEnd(buf);
                    boolean composing = cs >= 0 && ce > cs;
                    if (!composing) {
                        buf.replace(0, buf.length(), doc);
                        lastDoc = doc;
                        pendingDoc = null;
                    } else {
                        /* defer: apply once the composition ends; a newer deferred
                         * snapshot replaces an older one */
                        pendingDoc = doc; pendingSelStartCp = selStartCp; pendingSelEndCp = selEndCp;
                        pendingSeq = seq;
                    }
                } else {
                    pendingDoc = null;   /* the Editable already matches the push */
                }
                if (lastDoc.length() == 0) lastDoc = doc;
                /* a deferred update (composition still active) already stored its
                 * selection in pendingDoc: moving the live one now would place the
                 * caret from a document the Editable does not hold yet. It is
                 * applied with the text in applyPendingState, from one snapshot. */
                if (pendingDoc != null) return;
                /* the caret must live inside the EDITABLE, not the pushed doc: the
                 * text write is skipped when they disagree (deferred composition,
                 * racing IME edit), and a caret past buf.length() throws
                 * IndexOutOfBoundsException in Selection.setSelection */
                int n = buf.length();
                /* base/extent keep their order; each end clamps independently */
                int a = Math.max(0, Math.min(cpToUtf16(doc, selStartCp), n));
                int b = Math.max(0, Math.min(cpToUtf16(doc, selEndCp), n));
                if (a != Selection.getSelectionStart(buf) || b != Selection.getSelectionEnd(buf))
                    Selection.setSelection(buf, a, b);
                if (carriedCompose > 0) {
                    int caretCp = cpCount(doc, 0, b);
                    int from = Math.max(0, caretCp - carriedCompose);
                    setComposingRegion(cpToUtf16(doc, from), cpToUtf16(doc, caretCp));
                }
                lastSelStart = a; lastSelEnd = b;
                int compS = getComposingSpanStart(buf), compE = getComposingSpanEnd(buf);
                if (compS < 0 || compE <= compS) compS = compE = -1;
                InputMethodManager imm = (InputMethodManager) input.getContext()
                        .getSystemService(Context.INPUT_METHOD_SERVICE);
                if (imm != null) {
                    imm.updateSelection(input, a, b, compS, compE);
                    if (monitorCursor) sendCursorAnchorInfo();
                }
            }});
        }

        /* ---- CursorAnchorInfo: the IME's magnifier and preview position ---- */

        private void sendCursorAnchorInfo() {
            if (android.os.Build.VERSION.SDK_INT < 21 || input == null) return;
            int cs = getComposingSpanStart(getEditable()), ce = getComposingSpanEnd(getEditable());
            if (cs < 0 || ce <= cs) cs = ce = -1;
            CursorAnchorInfo.Builder ab = new CursorAnchorInfo.Builder();
            ab.setSelectionRange(lastSelStart, lastSelEnd);
            ab.setInsertionMarkerLocation(caretX, caretY, caretY + caretH, caretY + caretH, 0);
            /* the matrix maps the editor's view-local coordinates to the screen:
             * the identity only holds when the view sits at the window origin,
             * which split screen breaks, and the IME's preview follows it */
            android.graphics.Matrix matrix = new android.graphics.Matrix();
            if (input != null) {
                int[] loc = new int[2];
                input.getLocationOnScreen(loc);
                matrix.setTranslate(loc[0], loc[1]);
            }
            ab.setMatrix(matrix);
            InputMethodManager imm = (InputMethodManager) input.getContext()
                    .getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.updateCursorAnchorInfo(input, ab.build());
        }

        /* monitored getExtractedText requests: push the document after every state
         * change (Flutter's updateExtractedText) — Gboard's editing model re-reads
         * the field through this */
        private void sendExtractedText(InputMethodManager imm) {
            if (android.os.Build.VERSION.SDK_INT < 21 || input == null) return;
            Editable buf = getEditable();
            if (buf == null) return;
            ExtractedText et = new ExtractedText();
            et.text = buf;
            et.selectionStart = lastSelStart;
            et.selectionEnd = lastSelEnd;
            et.partialStartOffset = -1;
            et.partialEndOffset = -1;
            et.startOffset = 0;
            imm.updateExtractedText(input, extractToken, et);
        }

        /* ---- IME edits: BaseInputConnection does the work on the Editable, this
         * listener picks the change up ---- */

        @Override
        public boolean beginBatchEdit() {
            batchDepth++;
            super.beginBatchEdit();
            return true;
        }

        @Override
        public boolean endBatchEdit() {
            batchDepth--;
            boolean ok = super.endBatchEdit();
            if (batchDepth == 0) didChangeEditingState(true);
            return ok;
        }

        @Override
        public boolean commitText(CharSequence text, int newCursorPosition) {
            if (!mirrorActive) {
                /* event mode: no mirrored document to diff against — the commit goes
                 * through as text (ui->text_in, which every component reads). The
                 * composing span was already typed, so delete it first or the commit
                 * appends to it ("hel" + "hello" = "helhello") */
                nativeDeleteSpanCodepoints(composingCp);
                composingCp = 0;
                composingText = "";
                nativeCommitText(text.toString());
                return true;
            }
            super.commitText(text, newCursorPosition);
            didChangeEditingState(true);
            return true;
        }

        @Override
        public boolean setComposingText(CharSequence text, int newCursorPosition) {
            if (!mirrorActive) {
                /* event mode: the composing span is only tracked here. A span that
                 * grows by appending (one-time code "a" then "ab") commits only the
                 * new tail: deleting and retyping the whole span doubles undo steps
                 * and, in the same frame as the delete, the OTP input applies the
                 * text before the backspace (aa for ab). A rewritten span (autocorrect,
                 * a suggestion, a Korean syllable that changes as it is composed)
                 * deletes what differs from the old one and commits the rest: only
                 * the code points both spans share at the start are kept */
                String span = text.toString();
                int keepCp = 0;
                int keepU = 0;
                while (keepCp < composingCp && keepU < span.length() && keepU < composingText.length()
                        && span.codePointAt(keepU) == composingText.codePointAt(keepU)) {
                    keepU += Character.charCount(span.codePointAt(keepU));
                    keepCp++;
                }
                if (keepCp < composingCp) nativeDeleteSpanCodepoints(composingCp - keepCp);
                if (keepU < span.length()) nativeCommitText(span.substring(keepU));
                composingText = span;
                composingCp = cpCount(span, 0, span.length());
                return true;
            }
            if (text.length() == 0) super.commitText(text, newCursorPosition);
            else super.setComposingText(text, newCursorPosition);
            didChangeEditingState(true);
            return true;
        }

        /* getExtractedText: spell check / autofill read through here; record the
         * request so monitored updates can be pushed like Flutter's updateExtractedText */
        @Override
        public ExtractedText getExtractedText(ExtractedTextRequest request, int flags) {
            if (request != null && (flags & InputConnection.GET_EXTRACTED_TEXT_MONITOR) != 0)
                extractToken = request.token;
            /* spell check / autofill read through here: hand them the live Editable
             * and its selection (the base implementation's snapshot can lag or be
             * empty on a fullEditor connection) */
            Editable buf = getEditable();
            ExtractedText et = new ExtractedText();
            et.text = buf == null ? "" : buf;
            et.selectionStart = lastSelStart;
            et.selectionEnd = lastSelEnd;
            et.partialStartOffset = -1;
            et.partialEndOffset = -1;
            et.startOffset = 0;
            return et;
        }

        @Override
        public boolean finishComposingText() {
            /* event mode: the span stays typed but is no longer composing, so a
             * later commit must not delete it */
            if (!mirrorActive) { composingCp = 0; composingText = ""; }
            super.finishComposingText();
            didChangeEditingState(true);
            applyPendingState();
            return true;
        }

        /* a deferred native state applies here, when the composition is over */
        private void applyPendingState() {
            if (pendingDoc == null) return;
            String d = pendingDoc; int s = pendingSelStartCp, e = pendingSelEndCp;
            int g = pendingSeq;
            pendingDoc = null;
            setEditingState(d, s, e, g);
        }

        @Override
        public boolean deleteSurroundingText(int beforeLength, int afterLength) {
            if (!mirrorActive) {
                /* event mode: backspace goes through as a key event */
                /* the span shrinks with every backspace: a later commit must not
                 * delete text that is no longer composing */
                for (int i = 0; i < beforeLength; i++) {
                    if (composingCp > 0) dropComposingTail();
                    nativeKeyEvent(KeyEvent.KEYCODE_DEL, 0);
                }
                for (int i = 0; i < afterLength; i++)
                    nativeKeyEvent(KeyEvent.KEYCODE_FORWARD_DEL, 0);
                return true;
            }
            Editable buf = getEditable();
            if (buf == null || Selection.getSelectionStart(buf) == -1) return true;
            /* an IME backspace arrives as deleteSurroundingText even with an active
             * selection: super would delete one char before the selection start and
             * leave the selection — replace the selection instead (framework behavior) */
            int a = Selection.getSelectionStart(buf), b = Selection.getSelectionEnd(buf);
            if (a != b && a >= 0 && b >= 0 && beforeLength > 0 && afterLength == 0) {
                buf.replace(Math.min(a, b), Math.max(a, b), "");
                didChangeEditingState(true);
                return true;
            }
            super.deleteSurroundingText(beforeLength, afterLength);
            didChangeEditingState(true);
            return true;
        }

        @Override
        public boolean deleteSurroundingTextInCodePoints(int beforeLength, int afterLength) {
            if (!mirrorActive) {
                /* the span shrinks with every backspace: a later commit must not
                 * delete text that is no longer composing */
                for (int i = 0; i < beforeLength; i++) {
                    if (composingCp > 0) dropComposingTail();
                    nativeKeyEvent(KeyEvent.KEYCODE_DEL, 0);
                }
                for (int i = 0; i < afterLength; i++)
                    nativeKeyEvent(KeyEvent.KEYCODE_FORWARD_DEL, 0);
                return true;
            }
            Editable buf = getEditable();
            if (buf == null || Selection.getSelectionStart(buf) == -1) return true;
            int a = Selection.getSelectionStart(buf), b = Selection.getSelectionEnd(buf);
            if (a != b && a >= 0 && b >= 0 && beforeLength > 0 && afterLength == 0) {
                buf.replace(Math.min(a, b), Math.max(a, b), "");
                didChangeEditingState(true);
                return true;
            }
            super.deleteSurroundingTextInCodePoints(beforeLength, afterLength);
            didChangeEditingState(true);
            return true;
        }

        @Override
        public boolean setComposingRegion(int start, int end) {
            super.setComposingRegion(start, end);
            didChangeEditingState(true);
            return true;
        }

        @Override
        public boolean replaceText(int start, int end, CharSequence text,
                                   int newCursorPosition, android.view.inputmethod.TextAttribute attr) {
            if (!mirrorActive) {
                /* event mode: the Editable is not what the widget reads, so only a
                 * plain insertion is representable, as a commit */
                if (start != end) return false;
                nativeCommitText(text.toString());
                return true;
            }
            super.replaceText(start, end, text, newCursorPosition, attr);
            didChangeEditingState(true);
            return true;
        }

        /* IME cursor moves: super applies them to the Editable; report the caret to
         * native (\x07) — otherwise the native caret stays put and the next pushed-
         * back setEditingState drags the caret and the IME's preview back. */
        @Override
        public boolean setSelection(int start, int end) {
            /* event mode: an explicit caret move ends the tracked composing span */
            if (!mirrorActive && start != end) { composingCp = 0; composingText = ""; }
            boolean ok = super.setSelection(start, end);
            if (ok && input != null) {
                Editable buf = getEditable();
                if (buf != null) {
                    int n = buf.length();
                    int s = Math.max(0, Math.min(start, n)), e = Math.max(0, Math.min(end, n));
                    if (s != lastSelStart || e != lastSelEnd) {
                        lastSelStart = s; lastSelEnd = e;
                        String doc = buf.toString();
                        /* base/extent in their original order: the active caret end
                         * (extent) must not be normalized away from the anchor */
                        nativeSetSelection(cpCount(doc, 0, s), cpCount(doc, 0, e));
                    }
                }
            }
            didChangeEditingState(false);
            return ok;
        }

        @Override
        public boolean requestCursorUpdates(int cursorUpdateMode) {
            if ((cursorUpdateMode & InputConnection.CURSOR_UPDATE_IMMEDIATE) != 0)
                sendCursorAnchorInfo();
            monitorCursor = (cursorUpdateMode & InputConnection.CURSOR_UPDATE_MONITOR) != 0;
            return true;
        }

        /* ---- keys: DEL edits the Editable locally and the change listener forwards
         * the delta (Flutter's sendKeyEvent); other keys forward to the framework
         * (here: to native), which moves the caret and reports the change back
         * through setEditingState — for a caret-only move the content matches and no
         * foreign rewrite happens ---- */
        @Override
        public boolean sendKeyEvent(KeyEvent event) {
            if (event.getAction() != KeyEvent.ACTION_DOWN) return true;
            int code = event.getKeyCode();
            int uni = event.getUnicodeChar(event.getMetaState());
            boolean printable = uni > 0 && !Character.isISOControl(uni);
            if (!mirrorActive) {
                /* event mode: the Editable holds nothing real. A printable key is
                 * text the component reads from ui->text_in (the code editor, the
                 * one-time code input, the shortcut recorder); everything else is
                 * a key event the component applies to its own state */
                if (printable) {
                    /* both consumers: components that read keys (shortcut recorder)
                     * and ones that read ui->text_in (code editor, one-time code) */
                    nativeKeyEvent(code, event.getMetaState());
                    nativeCommitText(new String(Character.toChars(uni)));
                } else nativeKeyEvent(code, event.getMetaState());
                return true;
            }
            if (code == KeyEvent.KEYCODE_DEL || code == KeyEvent.KEYCODE_FORWARD_DEL) {
                Editable buf = getEditable();
                if (buf == null) return true;
                int a = Selection.getSelectionStart(buf), b = Selection.getSelectionEnd(buf);
                if (a < 0 || b < 0) return true;
                if (a != b) {
                    buf.replace(Math.min(a, b), Math.max(a, b), "");
                } else if (code == KeyEvent.KEYCODE_DEL) {
                    /* backspace removes the PRECEDING code point: walk left over a
                     * continuation char first, then fix the surrogate boundary, so
                     * an emoji (surrogate pair) is deleted as one unit */
                    String s = buf.toString();
                    int i = a - 1;
                    if (i >= 0 && Character.isLowSurrogate(s.charAt(i))) i--;
                    i = atBoundary(s, i, false);
                    if (i < a) buf.replace(i, a, "");
                } else {
                    String s = buf.toString();
                    int i = a + 1;
                    if (i < s.length() && Character.isHighSurrogate(s.charAt(i - 1))) i++;
                    i = atBoundary(s, i, true);
                    if (i > a) buf.replace(a, i, "");
                }
                didChangeEditingState(true);
                return true;
            }
            if (code == KeyEvent.KEYCODE_ENTER || code == KeyEvent.KEYCODE_NUMPAD_ENTER) {
                nativeKeyEvent(KeyEvent.KEYCODE_ENTER, event.getMetaState());
                return true;
            }
            /* a printable key arrives as a key press only: forward its character as
             * text too, so the field receives it (the native side drops the raw
             * code for printable keys it has no binding for) */
            if (printable && (event.getMetaState() & KeyEvent.META_CTRL_ON) == 0) {
                /* mirror mode: through the same ordered path as an IME commit, so
                 * the forwarded delta and the caret stay in step. Ctrl chords are
                 * shortcuts (Ctrl+A, Ctrl+V), not text: they go to native as keys */
                commitText(new String(Character.toChars(uni)), 1);
                return true;
            }
            nativeKeyEvent(code, event.getMetaState());
            return true;
        }

        /* the IME's action button (Done/Go/Next/Search): a forward, not an edit
         * (Flutter: sendAction over the channel) */
        @Override
        public boolean performEditorAction(int actionCode) {
            nativeKeyEvent(KeyEvent.KEYCODE_ENTER, 0);
            return true;
        }

        @Override
        public boolean reportFullscreenMode(boolean enabled) {
            return false;   /* the 1x1 view cannot host the fullscreen extract editor */
        }

        @Override
        public void closeConnection() {
            monitorCursor = false;
            extractToken = -1;
            super.closeConnection();
        }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        input = new CuiInputView(this);
        android.widget.FrameLayout.LayoutParams lp = new android.widget.FrameLayout.LayoutParams(
                android.view.ViewGroup.LayoutParams.MATCH_PARENT, android.view.ViewGroup.LayoutParams.MATCH_PARENT);
        /* the view covers the window so IME view-local coordinates equal window px:
         * the caret rect fed to CursorAnchorInfo needs a full-window coordinate space
         * (a 1x1 view's locals go negative for carets near the top, and Gboard's
         * magnifier silently ignores those) */
        lp.gravity = Gravity.BOTTOM | Gravity.START;
        addContentView(input, lp);
    }

    /* native editor focus changed: finish the outstanding composition and
     * restart the IME so stale composing text cannot reach the new editor */
    public void resetComposition() {
        runOnUiThread(() -> {
            if (ic != null) ic.finishComposingText();
            InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.restartInput(input);
        });
    }

    /* called from the native (glue) thread; the IME must be driven on the UI thread */
    public void showKeyboard() {
        runOnUiThread(() -> {
            input.setFocusable(true);
            input.setFocusableInTouchMode(true);
            input.requestFocus();
            InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.showSoftInput(input, 0);
        });
    }

    public void hideKeyboard() {
        runOnUiThread(() -> {
            InputMethodManager imm = (InputMethodManager) getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.hideSoftInputFromWindow(input.getWindowToken(), 0);
            input.setFocusable(false);
            input.setFocusableInTouchMode(false);
            input.clearFocus();
        });
    }

    /* setEditingState entry point from the native (glue) thread; the connection's
     * own setEditingState posts to the input view so all state updates and the
     * cursor-anchor notification run on the UI thread (as showKeyboard) */
    public void setEditingState(String text, int selStartCp, int selEndCp, int seq) {
        if (ic instanceof CuiConnection) ((CuiConnection) ic).setEditingState(text, selStartCp, selEndCp, seq);
        else runOnUiThread(() -> {
            pendingPushDoc = text; pendingPushSelA = selStartCp; pendingPushSelB = selEndCp;
            pendingPushSeq = seq;
        });
    }

    /* caret rect from the native backend's set_text_input_rect (window px);
     * fields and the cursor-anchor notification run on the UI thread */
    public void setCaretRect(float x, float y, float w, float h) {
        runOnUiThread(() -> {
            if (ic instanceof CuiConnection) {
                CuiConnection c = (CuiConnection) ic;
                /* the native side calls every frame: only a moved rect is news */
                if (c.caretX == x && c.caretY == y && c.caretW == w && c.caretH == h) return;
                c.caretX = x; c.caretY = y; c.caretW = w; c.caretH = h;
                if (c.monitorCursor) c.sendCursorAnchorInfo();
            }
        });
    }

    private native void nativeCommitText(String utf8);
    private native void nativeKeyEvent(int code, int meta);
    private native void nativeDeleteSpanCodepoints(int n);
    private native String nativeGetDocument(int[] sel);
    private native void nativeSetSelection(int startCp, int endCp);
    private native void nativeReplaceRange(int seq, int startCp, int delCp, String utf8, int selBaseCp, int selExtentCp);

    /* the focused field's kind from the last document snapshot, for inputType; false
     * when nothing is focused */
    private boolean nativePasswordField() {
        int[] meta = new int[4];
        nativeGetDocument(meta);
        return meta[3] != 0;
    }
}
