/* Multi-line text editing on a "textarea" node. Offsets are UTF-8 bytes.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
module bui.textarea;

import bui.internal.util : cstr;
import bui.kit;
import bui.node : Node, requireHandle;

/// A styled range: foreground and/or background color.
struct TextSpan {
    int start;
    int end;
    float[4] fg;
    float[4] bg;
    bool hasFg;
    bool hasBg;

    /// A foreground-only span.
    static TextSpan foreground(int start, int end, const float[4] rgba) {
        TextSpan span;
        span.start = start;
        span.end = end;
        span.fg[] = rgba[];
        span.hasFg = true;
        return span;
    }

    /// A background-only span.
    static TextSpan background(int start, int end, const float[4] rgba) {
        TextSpan span;
        span.start = start;
        span.end = end;
        span.bg[] = rgba[];
        span.hasBg = true;
        return span;
    }
}

/// Insert `text` at byte offset `offset`.
void insertText(Node textarea, int offset, string text) {
    BK_textarea_insert(requireHandle(textarea, "Textarea.insertText", "no textarea node"),
                       offset, cstr(text));
}

/// Delete bytes `start` up to (not including) `end`.
void deleteText(Node textarea, int start, int end) {
    BK_textarea_delete(requireHandle(textarea, "Textarea.deleteText", "no textarea node"),
                       start, end);
}

/// The caret byte offset.
int caret(Node textarea) {
    return BK_textarea_caret(requireHandle(textarea, "Textarea.caret", "no textarea node"));
}

/// Move the caret to byte offset `offset`.
void setCaret(Node textarea, int offset) {
    BK_textarea_set_caret(requireHandle(textarea, "Textarea.setCaret", "no textarea node"),
                          offset);
}

/// 0: the usual thin bar; 1: a solid block over the character at the caret.
void setCaretStyle(Node textarea, int style) {
    BK_textarea_set_caret_style(requireHandle(textarea, "Textarea.setCaretStyle",
                                             "no textarea node"), style);
}

int caretStyle(Node textarea) {
    return BK_textarea_caret_style(requireHandle(textarea, "Textarea.caretStyle",
                                                "no textarea node"));
}

/// Blink the caret (off by default: it stays steady, as Blender draws it).
void setCaretBlink(Node textarea, bool enabled) {
    BK_textarea_set_caret_blink(requireHandle(textarea, "Textarea.setCaretBlink",
                                             "no textarea node"), enabled ? 1 : 0);
}

/// Whether the caret blinks. See `setCaretBlink`.
bool caretBlink(Node textarea) {
    return BK_textarea_caret_blink(requireHandle(textarea, "Textarea.caretBlink",
                                                "no textarea node")) != 0;
}

/// Seconds per blink phase (default 0.53, clamped to at least 0.05).
void setCaretBlinkInterval(Node textarea, double seconds) {
    BK_textarea_set_caret_blink_interval(requireHandle(textarea, "Textarea.setCaretBlinkInterval",
                                                       "no textarea node"), seconds);
}

/// Seconds per blink phase. See `setCaretBlinkInterval`.
double caretBlinkInterval(Node textarea) {
    return BK_textarea_caret_blink_interval(requireHandle(textarea, "Textarea.caretBlinkInterval",
                                                          "no textarea node"));
}

/// Enable or disable the platform input method for this textarea.
void setImeEnabled(Node textarea, bool enabled) {
    BK_textarea_set_ime_enabled(requireHandle(textarea, "Textarea.setImeEnabled",
                                             "no textarea node"), enabled ? 1 : 0);
}

bool imeEnabled(Node textarea) {
    return BK_textarea_ime_enabled(requireHandle(textarea, "Textarea.imeEnabled",
                                               "no textarea node")) != 0;
}

/// Selection start and end byte offsets.
int[2] selection(Node textarea) {
    int start, end;
    BK_textarea_selection(requireHandle(textarea, "Textarea.selection", "no textarea node"),
                          &start, &end);
    return [start, end];
}

/// Select bytes `start` up to `end`.
void setSelection(Node textarea, int start, int end) {
    BK_textarea_set_selection(requireHandle(textarea, "Textarea.setSelection",
                                            "no textarea node"), start, end);
}

/// Replace the styled ranges.
///
/// Generic over the element type on purpose. `TextSpan` is the shape this
/// module documents, but a caller with its own span type — a lexer that must
/// not import the UI to describe a keyword — should not have to copy its array
/// into `TextSpan` just to match a struct name. Anything with `start`, `end`,
/// `fg`, `bg`, `hasFg` and `hasBg` goes straight through.
///
/// The two ways of saying "no spans" predate the parameter being generic and
/// still have to compile. `setSpans(textarea, [])` arrives here as `void[]`,
/// which has no elements to read fields from — and nothing to draw either.
/// `setSpans(textarea, null)` never gets here at all: a bare `null` has no
/// element type to deduce `S` from, so it lands on the overload below.
void setSpans(S)(Node textarea, S[] spans) {
    static if (is(S == void)) {
        BK_textarea_set_spans(requireHandle(textarea, "Textarea.setSpans",
                                            "no textarea node"), null, 0);
    }
    else {
        auto raw = new BKTextSpan[spans.length];
        foreach (i, span; spans) {
            raw[i].start = span.start;
            raw[i].end = span.end;
            raw[i].fg[] = span.fg[];
            raw[i].bg[] = span.bg[];
            raw[i].has_fg = span.hasFg ? 1 : 0;
            raw[i].has_bg = span.hasBg ? 1 : 0;
        }
        BK_textarea_set_spans(requireHandle(textarea, "Textarea.setSpans",
                                            "no textarea node"),
                              raw.ptr, cast(int) raw.length);
    }
}

/// Clear every span, which is what `setSpans(textarea, null)` has always
/// meant. Spelling it out is what keeps that call compiling: overload
/// resolution runs before the template can be instantiated and fails there.
void setSpans(Node textarea, typeof(null) spans) {
    setSpans!TextSpan(textarea, null);
}

/// Byte offset under window pixel `x`, `y`.
int indexAt(Node textarea, int x, int y) {
    return BK_textarea_index_at(requireHandle(textarea, "Textarea.indexAt", "no textarea node"),
                                x, y);
}

/// Scroll so byte offset `offset` is visible.
void see(Node textarea, int offset) {
    BK_textarea_see(requireHandle(textarea, "Textarea.see", "no textarea node"), offset);
}
