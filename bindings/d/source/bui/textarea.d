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

/// Replace bytes [`start`, `end`) with `text` as one undo step and report the
/// change to the host. Unlike rewriting the whole value, only that range is
/// touched, which is what keeps Enter/Tab/pairing a keystroke on a large file.
/// Returns true when the text changed.
bool replaceRange(Node textarea, int start, int end, const(char)[] text) {
    return BK_textarea_replace(requireHandle(textarea, "Textarea.replaceRange",
                                             "no textarea node"),
                               start, end, text.length ? text.ptr : null,
                               cast(int) text.length) != 0;
}

/// A zero-copy view of the text. It stays valid until the next edit to this
/// textarea; copy it (`idup`) if it must outlive one.
const(char)[] contents(Node textarea) {
    auto handle = requireHandle(textarea, "Textarea.contents", "no textarea node");
    const len = BK_textarea_length(handle);
    const ptr = cast(const(char)*) BK_textarea_text(handle);
    return ptr is null || len <= 0 ? null : ptr[0 .. len];
}

/// The byte length of the text, without scanning or copying it.
int contentsLength(Node textarea) {
    return BK_textarea_length(requireHandle(textarea, "Textarea.contentsLength",
                                            "no textarea node"));
}

/// The caret byte offset.
int caret(Node textarea) {
    return BK_textarea_caret(requireHandle(textarea, "Textarea.caret", "no textarea node"));
}

/// Zero-based logical line the caret is on. Soft-wrapped rows do not count.
int caretLine(Node textarea) {
    return BK_textarea_caret_line(requireHandle(textarea, "Textarea.caretLine",
                                                "no textarea node"));
}

/// The 1-based logical line number when visual line `line` begins a logical
/// line, or 0 when it is a wrapped continuation of the row above.
int lineNumber(Node textarea, int line) {
    return BK_textarea_line_number(requireHandle(textarea, "Textarea.lineNumber",
                                                 "no textarea node"), line);
}

/// How many logical lines the text has.
int lineCount(Node textarea) {
    return BK_textarea_line_count(requireHandle(textarea, "Textarea.lineCount",
                                                "no textarea node"));
}

/// Break long lines at the textarea's width (`true`) or keep one visual line
/// per logical line (`false`).
void setWrap(Node textarea, bool on) {
    BK_textarea_set_wrap(requireHandle(textarea, "Textarea.setWrap", "no textarea node"),
                         on ? 1 : 0);
}

/// Whether long lines currently wrap at the textarea's width.
bool wrap(Node textarea) {
    return BK_textarea_wrap(requireHandle(textarea, "Textarea.wrap",
                                          "no textarea node")) != 0;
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

/// Columns one tab character occupies when measured, drawn and hit-tested
/// (clamped to 1..16). The default is 4.
void setTabSize(Node textarea, int size) {
    BK_textarea_set_tab_size(requireHandle(textarea, "Textarea.setTabSize",
                                           "no textarea node"), size);
}

/// Columns one tab character occupies. See `setTabSize`.
int tabSize(Node textarea) {
    return BK_textarea_tab_size(requireHandle(textarea, "Textarea.tabSize",
                                             "no textarea node"));
}
