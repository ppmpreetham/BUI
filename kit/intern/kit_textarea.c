/* Multi-line text area (Tk Text, Qt QTextEdit/QPlainTextEdit).
 *
 * UTF-8 buffer with caret/selection, colored spans (tags), vertical
 * scrolling; editing keys follow the single-line field (Blender's word
 * jumps via BLI_str_cursor_step_utf8). Drawn on Blender's text-field
 * widget (wcol_text).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "kit_intern.h"

typedef enum { STRCUR_JUMP_NONE, STRCUR_JUMP_DELIM, STRCUR_JUMP_ALL } eStrCursorJumpType;
typedef enum { STRCUR_DIR_PREV, STRCUR_DIR_NEXT } eStrCursorJumpDirection;
void BLI_str_cursor_step_utf8(const char *str, int str_maxlen, int *pos,
                              eStrCursorJumpDirection direction, eStrCursorJumpType jump,
                              bool use_init_step);
void BLI_str_cursor_step_bounds_utf8(const char *str, int str_maxlen, int pos, int *r_start,
                                     int *r_end);

typedef BKTextSpan Span;

typedef struct TAData {
  char *text;
  int len, cap;
  int caret, anchor; /* anchor < 0: no selection */
  bool caret_cont; /* the caret was moved to a soft row's start and stays on that row */
  int ime_disabled;  /* modal Normal mode turns the platform IME off */
  int tab_size;      /* columns a tab character occupies when measured and drawn */
  float want_x;      /* column memory for Up/Down */
  int scroll;        /* first visible line */
  int *lines;        /* visual line start offsets */
  uchar *soft;       /* soft[i]: line i continues line i-1 (wrapped, no newline between) */
  int *hard;         /* hard[i]: 1-based logical line the visual line belongs to */
  int nlines, caplines;
  bool grow;     /* "grow": wraps at the width, and is sized by its lines (field-sizing: content) */
  bool wrap;     /* "wrap" 1: break long lines at the width; unset follows the look */
  bool wrap_set; /* "wrap" was given explicitly, so it overrides the look's default */
  int wrapped_px, wrapped_h; /* the wrap width (0: none) and node height the lines were made for */
  float wrapped_scale;       /* the node font scale the lines were measured at */
  bool bar_drag;            /* the scrollbar's thumb is being dragged */
  float pad[4];             /* CSS padding (top, right, bottom, left, CSS px) of a growing field */
  float max_h;              /* CSS max-height in CSS px of a growing field (0: none) */
  int measure_w; /* a width to measure the natural height at (0: the node's own) */
  Span *spans;
  int nspans;
  bool rows_set; /* "rows" was given (the browser look defaults to 2) */
  int caret_style; /* 0: thin bar, 1: solid block (modal editors) */
  double blink_t0; /* when the block caret last moved or the text changed */
  double blink_seen; /* the blink phase a frame last showed (bk_textarea_blink_due) */
  int blink_caret, blink_len;
  BKImeComp ime; /* the IME composition at the caret */
} TAData;

#define TAR(n) ((TAData *)(n)->ext)

static int line_h(void)
{
  return bk_iround(0.8f * bk_unit());
}

/* Browser look (Chrome's <textarea>): 1px border + 2px padding, 15px lines of
 * 13.33px text. Blender look: the text-field margins and 0.8 unit lines. */
static int ta_line_h(const BKNode *n)
{
  return BK_HTML(n) ? bk_iround(bk_hpx(15.0f)) : line_h();
}
static int ta_pad_x(const BKNode *n)
{
  return BK_HTML(n) ? bk_iround(bk_hpx(3.0f)) : bk_pad();
}
static int ta_pad_y(const BKNode *n)
{
  return BK_HTML(n) ? bk_iround(bk_hpx(3.0f)) : bk_pad() / 2;
}
/* The text's inset on a side (0 top, 1 right, 2 bottom, 3 left): the field's own, and for a growing
 * field its CSS padding too (its layout box has none: the text sits inside it). */
static int ta_ins(const BKNode *n, int side)
{
  const TAData *t = TAR(n);
  return ((side & 1) ? ta_pad_x(n) : ta_pad_y(n)) + (t->grow ? bk_iround(bk_hpx(t->pad[side])) : 0);
}

/* Events measure text at the size it is drawn with. */
static float ta_font_begin(const BKNode *n)
{
  const float saved = bk_text_scale;
  const float scale = n->font_scale > 0.0f ? n->font_scale : 1.0f;
  bk_text_scale = BK_HTML(n) ? scale * BK_HTML_SCALE() : scale;
  if (BK_HTML(n)) {
    bk_html_text_scale = bk_text_scale;
  }
  return saved;
}

static float ta_tab_px(const TAData *t)
{
  const int cols = (t && t->tab_size > 0) ? t->tab_size : 4;
  float sw = bk_text_width(" ", 1, false);
  if (sw <= 0.0f) {
    sw = bk_font_size() * 0.5f;
  }
  return sw * (float)cols;
}

/* Width of a byte range on one line, with each '\t' taking tab_size spaces. */
static float ta_width(const TAData *t, const char *s, int len)
{
  float w = 0.0f;
  int seg = 0;
  const float tab = ta_tab_px(t);
  for (int i = 0; i < len; i++) {
    if (s[i] == '\t') {
      if (i > seg) {
        w += bk_text_width(s + seg, i - seg, false);
      }
      w += tab;
      seg = i + 1;
    }
  }
  if (len > seg) {
    w += bk_text_width(s + seg, len - seg, false);
  }
  return w;
}

static void ta_draw_run_f(const TAData *t, float x, float baseline, const char *s, int len,
                          const float col[4])
{
  float cx = x;
  int seg = 0;
  const float tab = ta_tab_px(t);
  for (int i = 0; i < len; i++) {
    if (s[i] == '\t') {
      if (i > seg) {
        bk_text_f(cx, baseline, s + seg, i - seg, col, false);
        cx += bk_text_width(s + seg, i - seg, false);
      }
      cx += tab;
      seg = i + 1;
    }
  }
  if (len > seg) {
    bk_text_f(cx, baseline, s + seg, len - seg, col, false);
  }
}

static void ta_draw_run(const TAData *t, float x, float baseline, const char *s, int len,
                        const uchar col[4])
{
  float f[4];
  bk_rgba(col, f);
  ta_draw_run_f(t, x, baseline, s, len, f);
}

/* IME composition runs are measured and drawn with the textarea's tab width. */
static float ta_ime_caret_offset(const TAData *t, const BKImeComp *c)
{
  if (c->len == 0 || c->cursor < 0) {
    return 0.0f;
  }
  return ta_width(t, c->text, BK_MIN(c->cursor, c->len));
}

static void ta_ime_draw_underline(const TAData *t, const BKImeComp *c, float x, float bottom,
                                  float clip_w, const uchar color[4])
{
  if (c->len == 0) {
    return;
  }
  const float y = bottom - 6.0f;
  const float w = BK_MIN(ta_width(t, c->text, c->len), clip_w - 2.0f);
  bk_fill(floorf(x), y - 1.0f, w, 1.0f, color);
  if (c->sel_start >= 0 && c->sel_end > c->sel_start && c->sel_end <= c->len) {
    const float sx = x + ta_width(t, c->text, c->sel_start);
    const float sw = ta_width(t, c->text + c->sel_start, c->sel_end - c->sel_start);
    bk_fill(floorf(sx), y - 2.0f, BK_MIN(sw, clip_w - 2.0f), 2.0f, color);
  }
}

/* The glyph a block caret covers: the character after the caret in the text,
 * or the IME preedit character under the composition cursor when one is shown
 * (the caret sits inside the preedit then). Returns its advance; `*s` is NULL
 * when there is no character (end of line or end of preedit) and the block is
 * half an em wide with nothing to redraw inside it. */
static bool ta_block_caret_glyph(const TAData *t, int line_b, const char **s, int *len,
                                 float *adv)
{
  if (t->ime.len > 0 && (t->ime.cursor < 0 || t->ime.cursor < t->ime.len)) {
    const int off = t->ime.cursor < 0 ? 0 : t->ime.cursor;
    int ce = off;
    BLI_str_cursor_step_utf8(t->ime.text, t->ime.len, &ce, STRCUR_DIR_NEXT, STRCUR_JUMP_NONE, true);
    if (ce <= off) {
      ce = off + 1;
    }
    if (ce > t->ime.len) {
      ce = t->ime.len;
    }
    *s = t->ime.text + off;
    *len = ce - off;
    *adv = BK_MAX(1.0f, floorf(ta_width(t, *s, *len)));
    return true;
  }
  if (t->caret < line_b) {
    int ce = t->caret;
    BLI_str_cursor_step_utf8(t->text, t->len, &ce, STRCUR_DIR_NEXT, STRCUR_JUMP_NONE, true);
    if (ce <= t->caret) {
      ce = t->caret + 1;
    }
    *s = t->text + t->caret;
    *len = ce - t->caret;
    *adv = BK_MAX(1.0f, floorf(ta_width(t, *s, *len)));
    return true;
  }
  *s = NULL;
  *len = 0;
  *adv = BK_MAX(1.0f, floorf(bk_font_size() * 0.5f));
  return false;
}

/* The end of the visual line starting at `start` inside a hard line whose end
 * is `b`: the rest of the line when it fits, else the last space that fits or
 * the byte where the width is passed. `perChar` adds glyph advances, for an
 * explicit wrap on a monospace editor; the browser look keeps measuring whole
 * prefixes so a proportional face breaks where it is drawn. */
static int ta_wrap_end(const TAData *t, bool perChar, int start, int b, int wrap_px)
{
  if (wrap_px <= 0 || start >= b) {
    return b;
  }
  if (!perChar && ta_width(t, t->text + start, b - start) <= (float)wrap_px) {
    return b;
  }
  int i = start, after_space = -1;
  float w = 0.0f;
  const float tab = ta_tab_px(t);
  while (i < b) {
    int nx = i;
    BLI_str_cursor_step_utf8(t->text, t->len, &nx, STRCUR_DIR_NEXT, STRCUR_JUMP_NONE, true);
    if (nx <= i) {
      nx = i + 1;
    }
    if (nx > b) {
      nx = b;
    }
    float step;
    if (perChar) {
      step = t->text[i] == '\t' ? tab : bk_text_width(t->text + i, nx - i, false);
    }
    else {
      step = ta_width(t, t->text + start, nx - start) - w;
    }
    if (w + step > (float)wrap_px && i > start) {
      break;
    }
    w += step;
    if (t->text[i] == ' ') {
      after_space = nx;
    }
    i = nx;
  }
  if (i >= b) {
    return b;
  }
  return after_space > start ? after_space : i;
}

/* The text as visual lines: one per '\n'-separated line, and for wrap_px > 0 each of those broken
 * where it passes wrap_px (after the last space that fits, else inside the word). With store, the
 * line starts (and whether each continues the line before) are kept. Returns the line count. */
static int ta_split(BKNode *n, TAData *t, int wrap_px, bool store)
{
  const float saved = ta_font_begin(n);
  const bool perChar = !t->grow && !BK_HTML(n);
  int count = 0;
  int hard_no = 0;
  int a = 0;
  for (;;) {
    int b = a;
    while (b < t->len && t->text[b] != '\n') {
      b++;
    }
    hard_no++;
    int start = a;
    for (;;) {
      int end = ta_wrap_end(t, perChar, start, b, wrap_px);
      if (store) {
        if (count == t->caplines) {
          t->caplines = t->caplines ? t->caplines * 2 : 64;
          t->lines = (int *)realloc(t->lines, sizeof(int) * (size_t)t->caplines);
          t->soft = (uchar *)realloc(t->soft, (size_t)t->caplines);
          t->hard = (int *)realloc(t->hard, sizeof(int) * (size_t)t->caplines);
        }
        t->lines[count] = start;
        t->soft[count] = start != a;
        t->hard[count] = hard_no;
      }
      count++;
      if (end >= b) {
        break;
      }
      start = end;
    }
    if (b >= t->len) {
      break;
    }
    a = b + 1;
  }
  bk_text_scale = saved;
  return count;
}

/* Whether long lines break at the width: a growing field's do, an explicit
 * "wrap" says so on any look, and the browser look wraps unless wrap="off". */
static bool ta_wraps(const BKNode *n)
{
  const TAData *t = TAR(n);
  return t->grow || (t->wrap_set ? t->wrap : BK_HTML(n));
}

/* The width the text may use in a node of outer width w (0: lines don't wrap). */
static int ta_wrap_px(const BKNode *n, int w)
{
  return ta_wraps(n) && w > 0 ? BK_MAX(1, w - ta_ins(n, 1) - ta_ins(n, 3)) : 0;
}

static int visible_lines(const BKNode *n);

/* Blender's text box scroller (ui_draw_but_TEXTBOX): a slim track along the right edge, drawn when the
 * text has more lines than fit. */
static int ta_bar_w(void)
{
  return BK_MAX(2, bk_iround(bk_hpx(5.0f)));
}
static int ta_bar_pad(void)
{
  return BK_MAX(1, bk_iround(bk_hpx(2.0f)));
}

/* The wrap width actually in effect: the kit's own scroller takes its column
 * when it is drawn (the browser look only; Blender's text box leaves the bar
 * to its host). Full indexing and the incremental re-split share this. */
static int ta_wrap_eff(const BKNode *n, int wrap, int nlines)
{
  if (wrap > 0 && BK_HTML(n) && n->h > 0 && ta_wraps(n) && nlines > visible_lines(n)) {
    return BK_MAX(1, wrap - ta_bar_w() - ta_bar_pad());
  }
  return wrap;
}

static void ta_reindex(BKNode *n)
{
  TAData *t = TAR(n);
  const int wrap = ta_wrap_px(n, n->w);
  t->wrapped_px = wrap;
  t->wrapped_h = n->h;
  t->wrapped_scale = n->font_scale;
  t->nlines = ta_split(n, t, wrap, true);
  const int eff = ta_wrap_eff(n, wrap, t->nlines);
  if (eff != wrap) {
    /* the scroller takes its width from the text */
    t->nlines = ta_split(n, t, eff, true);
  }
}

/* The data, with the lines wrapped for the node's current width (and look: "html" can come later). */
static TAData *ta_sync(const BKNode *n)
{
  TAData *t = TAR(n);
  const int wrap = ta_wrap_px(n, n->w);
  if (wrap != t->wrapped_px ||
      (wrap > 0 && (t->wrapped_h != n->h || t->wrapped_scale != n->font_scale))) {
    ta_reindex((BKNode *)n);
  }
  return t;
}
#define TA(n) ta_sync(n)

static int line_end(const TAData *t, int line)
{
  return line + 1 < t->nlines ? t->lines[line + 1] - (t->soft[line + 1] ? 0 : 1) : t->len;
}

/* Whether the line ends at a newline rather than at a wrap or the end of the text. */
static bool line_hard_end(const TAData *t, int line)
{
  return line + 1 < t->nlines && !t->soft[line + 1];
}

static int line_of(const TAData *t, int off)
{
  int lo = 0, hi = t->nlines - 1;
  while (lo < hi) {
    const int mid = (lo + hi + 1) / 2;
    if (t->lines[mid] <= off) {
      lo = mid;
    }
    else {
      hi = mid - 1;
    }
  }
  return lo;
}

/* The visual line that owns `off`. At a soft break two rows share the offset:
 * the earlier one keeps it, so the caret shows at the end of the wrapped row
 * rather than at the start of the next one, and End does not jump rows.
 * Up/Down/Home landing on a continuation row's start set t->caret_cont: the
 * caret then belongs to that row instead (only for t->caret, not queries). */
static int caret_line_of(const TAData *t, int off)
{
  int line = line_of(t, off);
  if (line > 0 && t->soft[line] && t->lines[line] == off &&
      !(off == t->caret && t->caret_cont)) {
    line--;
  }
  return line;
}

static void ta_init(BKNode *n)
{
  TAData *t = (TAData *)calloc(1, sizeof(TAData));
  t->cap = 64;
  t->text = (char *)calloc(1, (size_t)t->cap);
  t->anchor = -1;
  t->tab_size = 4;
  n->ext = t;
  ta_reindex(n);
  n->rows = 8;
}

static void ta_free(BKNode *n)
{
  TAData *t = TAR(n);
  bk_ime_comp_free(&t->ime);
  free(t->text);
  free(t->lines);
  free(t->soft);
  free(t->hard);
  free(t->spans);
  free(t);
}

BKImeComp *bk_textarea_ime(BKNode *n)
{
  return &TA(n)->ime;
}

static void ta_emit_change(BKNode *n)
{
  bk_invalidate(n);
  bk_emit(n, BK_EV_CHANGE, NULL, TAR(n)->caret, 0);
}

/* Whether `p` points into this textarea's own buffer (a borrowed slice). */
static bool ta_owns_ptr(const TAData *t, const char *p)
{
  const uintptr_t base = (uintptr_t)t->text;
  const uintptr_t at = (uintptr_t)p;
  return at >= base && at <= base + (uintptr_t)t->len;
}

static void ta_insert_raw_len(TAData *t, int off, const char *s, int n)
{
  if (n <= 0) {
    return;
  }
  char *own = NULL;
  if (ta_owns_ptr(t, s)) { /* the buffer moves below: copy the source first */
    own = (char *)malloc((size_t)n);
    memcpy(own, s, (size_t)n);
    s = own;
  }
  if (t->len + n + 1 > t->cap) {
    t->cap = t->len + n + 64;
    t->text = (char *)realloc(t->text, (size_t)t->cap);
  }
  off = BK_CLAMP(off, 0, t->len);
  memmove(t->text + off + n, t->text + off, (size_t)(t->len - off + 1));
  memcpy(t->text + off, s, (size_t)n);
  free(own);
  t->len += n;
  /* keep spans attached to their text */
  for (int i = 0; i < t->nspans; i++) {
    if (t->spans[i].start >= off) {
      t->spans[i].start += n;
    }
    if (t->spans[i].end > off) {
      t->spans[i].end += n;
    }
  }
}

static void ta_insert_raw(TAData *t, int off, const char *s)
{
  ta_insert_raw_len(t, off, s, s ? (int)strlen(s) : 0);
}

static void ta_delete_raw(TAData *t, int a, int b)
{
  a = BK_CLAMP(a, 0, t->len);
  b = BK_CLAMP(b, a, t->len);
  memmove(t->text + a, t->text + b, (size_t)(t->len - b + 1));
  t->len -= b - a;
  for (int i = 0; i < t->nspans; i++) {
    Span *s = &t->spans[i];
    s->start = s->start >= b ? s->start - (b - a) : BK_MIN(s->start, a);
    s->end = s->end >= b ? s->end - (b - a) : BK_MIN(s->end, a);
  }
}

/* Rebuild the line starts after `removed` bytes at `start` became `inserted`
 * bytes. Only the hard lines the edit touched are split again and every later
 * line start moves by the length delta, so a keystroke in a multi-megabyte
 * file costs the edited line instead of the file. Wrapped text keeps the full
 * split: a wrap can move lines around. */
static void ta_reindex_edit(BKNode *n, int start, int removed, int inserted)
{
  TAData *t = TAR(n);
  const int rawWrap = ta_wrap_px(n, n->w);
  /* The browser look keeps the full split: its proportional faces measure
   * whole prefixes, and a wrap there is not a byte-local edit. An explicit
   * wrap re-splits only the logical lines the edit touched, like the unwrapped
   * path, so typing stays a line's work in either mode. */
  if (rawWrap != t->wrapped_px || (rawWrap > 0 && (t->grow || BK_HTML(n))) ||
      t->nlines <= 0 || t->caplines <= 0) {
    ta_reindex(n);
    return;
  }
  const int wrap = ta_wrap_eff(n, rawWrap, t->nlines);
  const int oldLen = t->len - inserted + removed;
  const int delta = inserted - removed;
  if (start < 0) start = 0;
  if (start > oldLen) start = oldLen;
  int oldEnd = start + removed;
  if (oldEnd > oldLen) oldEnd = oldLen;

  /* The hard line holding `start` ... */
  int hb = line_of(t, start);
  while (hb > 0 && t->soft[hb]) hb--;
  /* ... through the hard line the old range ended in. A deletion that took a
   * newline merges the next line in, so the end offset itself names the line
   * that has to be split again. */
  int lastPos = removed > 0 ? oldEnd : start;
  if (lastPos < 0) lastPos = 0;
  if (lastPos > oldLen) lastPos = oldLen;
  int he = line_of(t, lastPos);
  while (he + 1 < t->nlines && t->soft[he + 1]) he++;

  const int blockStart = t->lines[hb];
  int blockEndOld = oldLen;
  if (he + 1 < t->nlines) {
    blockEndOld = t->lines[he + 1] - 1; /* the '\n' before the next hard line */
  }
  const int blockEndNew = blockEndOld + delta;
  const int hardBase = t->hard[hb] - 1; /* logical lines before this block */
  const int oldHard = t->hard[he] - hardBase;

  const float saved = ta_font_begin(n); /* public edits and undo replay have no scaled handler */
  int cap = 8, count = 0, newHard = 0;
  int *starts = (int *)malloc(sizeof(int) * (size_t)cap);
  uchar *softs = (uchar *)malloc((size_t)cap);
  int a = blockStart;
  for (;;) {
    int b = a;
    while (b < blockEndNew && t->text[b] != '\n') b++;
    newHard++;
    int s = a;
    for (;;) {
      if (count == cap) {
        cap *= 2;
        starts = (int *)realloc(starts, sizeof(int) * (size_t)cap);
        softs = (uchar *)realloc(softs, (size_t)cap);
      }
      starts[count] = s;
      softs[count] = (uchar)(s != a);
      count++;
      if (wrap <= 0) {
        break;
      }
      const int e = ta_wrap_end(t, true, s, b, wrap);
      if (e >= b) {
        break;
      }
      s = e;
    }
    if (b >= blockEndNew) {
      break;
    }
    a = b + 1;
  }

  const int tail = t->nlines - (he + 1);
  const int newTotal = hb + count + tail;
  if (newTotal > t->caplines) {
    t->caplines = newTotal + 64;
    t->lines = (int *)realloc(t->lines, sizeof(int) * (size_t)t->caplines);
    t->soft = (uchar *)realloc(t->soft, (size_t)t->caplines);
    t->hard = (int *)realloc(t->hard, sizeof(int) * (size_t)t->caplines);
  }
  const int hardDelta = newHard - oldHard;
  for (int i = he + 1; i < t->nlines; i++) {
    t->lines[i] += delta;
    t->hard[i] += hardDelta;
  }
  if (tail > 0) {
    memmove(&t->lines[hb + count], &t->lines[he + 1], sizeof(int) * (size_t)tail);
    memmove(&t->soft[hb + count], &t->soft[he + 1], (size_t)tail);
    memmove(&t->hard[hb + count], &t->hard[he + 1], sizeof(int) * (size_t)tail);
  }
  int hardNo = hardBase + 1;
  for (int i = 0; i < count; i++) {
    if (i > 0 && !softs[i]) {
      hardNo++;
    }
    t->lines[hb + i] = starts[i];
    t->soft[hb + i] = softs[i];
    t->hard[hb + i] = hardNo;
  }
  t->nlines = newTotal;
  bk_text_scale = saved;
  free(starts);
  free(softs);
}

/* One undoable edit: record the delta, change the bytes, move the line index. */
static void ta_edit_delete(BKNode *n, int a, int b)
{
  TAData *t = TAR(n);
  if (b <= a) {
    return;
  }
  bk_undo_record_text(n, a, t->text + a, b - a, "", 0);
  ta_delete_raw(t, a, b);
  t->caret_cont = false;
  ta_reindex_edit(n, a, b - a, 0);
}

static void ta_edit_insert(BKNode *n, int off, const char *s, int len)
{
  TAData *t = TAR(n);
  if (len <= 0) {
    return;
  }
  bk_undo_record_text(n, off, NULL, 0, s, len);
  ta_insert_raw_len(t, off, s, len);
  t->caret_cont = false;
  ta_reindex_edit(n, off, 0, len);
}

void BK_textarea_insert(BKNode *n, int off, const char *text)
{
  TAData *t = TA(n);
  const int len = text ? (int)strlen(text) : 0;
  off = BK_CLAMP(off, 0, t->len);
  ta_insert_raw_len(t, off, text ? text : "", len);
  if (t->caret >= off) {
    t->caret += len;
  }
  t->caret_cont = false;
  t->anchor = -1;
  ta_reindex_edit(n, off, 0, len);
  if (len > 0) {
    bk_undo_forget_text_deltas(n); /* not recorded: old delta offsets no longer hold */
  }
  bk_invalidate(n);
}

void BK_textarea_delete(BKNode *n, int a, int b)
{
  TAData *t = TA(n);
  a = BK_CLAMP(a, 0, t->len);
  b = BK_CLAMP(b, a, t->len);
  ta_delete_raw(t, a, b);
  if (t->caret > a) {
    t->caret = BK_MAX(a, t->caret - (b - a));
  }
  t->caret_cont = false;
  t->anchor = -1;
  ta_reindex_edit(n, a, b - a, 0);
  if (b > a) {
    bk_undo_forget_text_deltas(n); /* not recorded: old delta offsets no longer hold */
  }
  bk_invalidate(n);
}

/* Replace [start, end) with `len` bytes of `text` as one undo step, with the
 * change reported to the host. The buffer is touched only in that range. */
int BK_textarea_replace(BKNode *n, int start, int end, const char *text, int len)
{
  TAData *t = TA(n);
  const int oldLen = t->len;
  start = BK_CLAMP(start, 0, oldLen);
  end = BK_CLAMP(end, start, oldLen);
  if (text == NULL) {
    text = "";
    len = 0;
  }
  if (len < 0) {
    len = (int)strlen(text);
  }
  if (len > 0 && memchr(text, '\0', (size_t)len) != NULL) {
    return 0; /* NUL-terminated UTF-8 buffer: an embedded NUL cannot be stored or replayed */
  }
  if (end == start && len == 0) {
    return 0;
  }
  if (end - start == len && len > 0 && memcmp(t->text + start, text, (size_t)len) == 0) {
    return 0;
  }
  char *own = NULL;
  if (len > 0 && ta_owns_ptr(t, text)) { /* snapshot before deletion moves the buffer */
    own = (char *)malloc((size_t)len);
    if (!own) {
      return 0;
    }
    memcpy(own, text, (size_t)len);
    text = own;
  }
  const bool recorded = bk_undo_record_text_force(n, start, t->text + start, end - start,
                                                  text, len);
  if (end > start) {
    ta_delete_raw(t, start, end);
  }
  if (len > 0) {
    ta_insert_raw_len(t, start, text, len);
  }
  free(own);
  if (t->caret >= end) {
    t->caret += len - (end - start);
  }
  else if (t->caret > start) {
    t->caret = start + len;
  }
  t->caret_cont = false;
  t->anchor = -1;
  ta_reindex_edit(n, start, end - start, len);
  if (!recorded) {
    bk_undo_forget_text_deltas(n); /* changed without an entry: stale deltas must not replay */
  }
  bk_invalidate(n);
  bk_emit(n, BK_EV_CHANGE, NULL, t->caret, 0);
  return 1;
}

/* The start of the UTF-8 character holding byte `at`: the caret never rests
 * on a continuation byte after replaying a delta. */
static int utf8_char_start(const TAData *t, int at)
{
  at = BK_CLAMP(at, 0, t->len);
  while (at > 0 && at < t->len && ((uchar)t->text[at] & 0xC0) == 0x80) {
    at--;
  }
  return at;
}

void bk_textarea_replace_raw(BKNode *n, int off, const char *from, const char *to)
{
  TAData *t = TA(n);
  const int fromLen = from ? (int)strlen(from) : 0;
  const int toLen = to ? (int)strlen(to) : 0;
  off = BK_CLAMP(off, 0, t->len);
  int cut = fromLen;
  if (off + cut > t->len) {
    cut = t->len - off;
  }
  if (cut > 0) {
    ta_delete_raw(t, off, off + cut);
  }
  if (toLen > 0) {
    ta_insert_raw_len(t, off, to, toLen);
  }
  t->caret = utf8_char_start(t, off + toLen);
  t->caret_cont = false;
  t->anchor = -1;
  ta_reindex_edit(n, off, cut, toLen);
  bk_invalidate(n);
}

int BK_textarea_length(BKNode *n)
{
  return TA(n)->len;
}

int BK_textarea_caret_line(BKNode *n)
{
  TAData *t = TA(n);
  const int visual = line_of(t, BK_CLAMP(t->caret, 0, t->len));
  return t->hard[visual] - 1;
}

/* 1-based logical line number when `visual` starts a logical line, 0 when the
 * row is a wrapped continuation of the one above. A gutter draws the number
 * only in the first case, so soft rows stay unnumbered. */
int BK_textarea_line_number(BKNode *n, int visual)
{
  TAData *t = TA(n);
  if (visual < 0 || visual >= t->nlines || t->soft[visual]) {
    return 0;
  }
  return t->hard[visual];
}

int BK_textarea_line_count(BKNode *n)
{
  TAData *t = TA(n);
  return t->nlines > 0 ? t->hard[t->nlines - 1] : 1;
}

void BK_textarea_set_wrap(BKNode *n, int on)
{
  TAData *t = TA(n);
  const bool next = on != 0;
  if (t->wrap_set && t->wrap == next) {
    return;
  }
  t->wrap = next;
  t->wrap_set = true;
  ta_reindex(n);
  bk_invalidate(n);
}

int BK_textarea_wrap(BKNode *n)
{
  return ta_wraps(n) ? 1 : 0;
}

int BK_textarea_caret(BKNode *n)
{
  return TA(n)->caret;
}

void BK_textarea_set_caret(BKNode *n, int off)
{
  TA(n)->caret = BK_CLAMP(off, 0, TA(n)->len);
  TA(n)->caret_cont = false;
  TA(n)->anchor = -1;
  bk_invalidate(n);
}

int BK_textarea_selection(BKNode *n, int *a, int *b)
{
  TAData *t = TA(n);
  if (t->anchor < 0 || t->anchor == t->caret) {
    return 0;
  }
  *a = BK_MIN(t->anchor, t->caret);
  *b = BK_MAX(t->anchor, t->caret);
  return 1;
}

void BK_textarea_set_selection(BKNode *n, int a, int b)
{
  TAData *t = TA(n);
  t->anchor = BK_CLAMP(a, 0, t->len);
  t->caret = BK_CLAMP(b, 0, t->len);
  t->caret_cont = false;
  bk_invalidate(n);
}

void BK_textarea_set_spans(BKNode *n, const BKTextSpan *spans, int count)
{
  TAData *t = TA(n);
  free(t->spans);
  t->spans = (Span *)calloc((size_t)BK_MAX(1, count), sizeof(Span));
  memcpy(t->spans, spans, sizeof(Span) * (size_t)count);
  t->nspans = count;
  bk_invalidate(n);
}

static int visible_lines(const BKNode *n)
{
  return BK_MAX(1, (n->h - ta_ins(n, 0) - ta_ins(n, 2)) / ta_line_h(n));
}

static void ta_view(BKNode *n, int axis, int *first, int *vis, int *total)
{
  if (axis == 0) { /* lines */
    *first = TA(n)->scroll;
    *vis = visible_lines(n);
    *total = TA(n)->nlines;
  }
}

static void ta_set_view(BKNode *n, int axis, int first)
{
  if (axis == 0) {
    TA(n)->scroll = first;
  }
}

void BK_textarea_see(BKNode *n, int off)
{
  TAData *t = TA(n);
  const int line = caret_line_of(t, BK_CLAMP(off, 0, t->len)), vis = visible_lines(n);
  if (line < t->scroll) {
    t->scroll = line;
  }
  else if (line >= t->scroll + vis) {
    t->scroll = line - vis + 1;
  }
  bk_invalidate(n);
}

/* Set/get the whole text through the generic "value" property. */
int bk_textarea_set_text(BKNode *n, const char *s)
{
  TAData *t = TA(n);
  const char *next = s ? s : "";
  char *own = NULL;
  if (s && ta_owns_ptr(t, next)) { /* the setter reads the buffer while editing it */
    const size_t len = strlen(next);
    own = (char *)malloc(len + 1);
    if (own) {
      memcpy(own, next, len + 1);
      next = own;
    }
  }
  const int nextLen = (int)strlen(next);
  int p = 0;
  while (p < t->len && p < nextLen && t->text[p] == next[p]) {
    p++;
  }
  int q = 0;
  while (q < t->len - p && q < nextLen - p &&
         t->text[t->len - 1 - q] == next[nextLen - 1 - q]) {
    q++;
  }
  const int oldMid = t->len - p - q;
  const int newMid = nextLen - p - q;
  if (oldMid > 0 || newMid > 0) {
    const bool recorded = bk_undo_record_text(n, p, t->text + p, oldMid, next + p, newMid);
    if (oldMid > 0) {
      ta_delete_raw(t, p, p + oldMid);
    }
    if (newMid > 0) {
      ta_insert_raw_len(t, p, next + p, newMid);
    }
    if (!recorded) {
      bk_undo_forget_text_deltas(n); /* changed without an entry: stale deltas must not replay */
    }
  }
  free(own);
  t->nspans = 0;
  t->caret = BK_MIN(t->caret, t->len);
  t->caret_cont = false;
  t->anchor = -1;
  ta_reindex(n);
  bk_invalidate(n);
  return 1;
}

const char *bk_textarea_text(BKNode *n)
{
  return TA(n)->text;
}

const char *BK_textarea_text(BKNode *n)
{
  return TA(n)->text;
}

void BK_textarea_set_caret_style(BKNode *n, int style)
{
  TAData *t = TA(n);
  const int next = style ? 1 : 0;
  if (t->caret_style == next) {
    return;
  }
  t->caret_style = next;
  bk_invalidate(n);
}

bool bk_textarea_ime_allowed(BKNode *n)
{
  return TA(n) && !TA(n)->ime_disabled;
}

void BK_textarea_set_ime_enabled(BKNode *n, int enabled)
{
  TAData *t = TA(n);
  const int off = enabled ? 0 : 1;
  if (!t || t->ime_disabled == off) {
    return;
  }
  if (off) {
    /* Commit an active composition before IME is disabled: after that the IME
     * layer can no longer find this field (bk_ime_comp returns NULL), so the
     * preedit would be erased instead of inserted as text. */
    BKContext *ctx = bk_ctx(n);
    if (ctx && ctx->focus == n) {
      bk_ime_commit(ctx);
    }
    /* Also clear a remaining (e.g. empty) composition: composition-end events
     * are refused while disabled, so a stale composing flag would swallow
     * text and Escape once IME is enabled again. */
    if (t->ime.composing || t->ime.len) {
      t->ime.composing = false;
      bk_ime_comp_set(&t->ime, &(BKImeEvent){"", "", -1, -1, -1});
    }
  }
  t->ime_disabled = off;
  bk_invalidate(n);
}

int BK_textarea_ime_enabled(BKNode *n)
{
  return TA(n) && !TA(n)->ime_disabled;
}

int BK_textarea_caret_style(BKNode *n)
{
  return TA(n)->caret_style;
}

#define TA_CARET_BLINK_S 0.53

static void ta_blink_sync(TAData *t, double now)
{
  if (t->blink_t0 <= 0.0 || t->caret != t->blink_caret || t->len != t->blink_len) {
    t->blink_t0 = now;
    t->blink_seen = -1.0;
    t->blink_caret = t->caret;
    t->blink_len = t->len;
  }
}

/* The toggle instant of the blink phase at `now`. */
static double ta_blink_toggle(const TAData *t, double now)
{
  return t->blink_t0 + floor((now - t->blink_t0) / TA_CARET_BLINK_S) * TA_CARET_BLINK_S;
}

bool bk_textarea_caret_visible(BKNode *n)
{
  TAData *t = TA(n);
  const double now = bk_time();
  if (!t) {
    return true;
  }
  ta_blink_sync(t, now);
  t->blink_seen = ta_blink_toggle(t, now); /* the phase this paint shows */
  return (((long)((now - t->blink_t0) / TA_CARET_BLINK_S)) & 1) == 0;
}

/* Whether the caret's blink phase moved past what was last painted: the
 * custom timer redraws the textarea only then instead of on every wake. */
bool bk_textarea_blink_due(BKNode *n, double now)
{
  TAData *t = TA(n);
  if (!t || t->blink_t0 <= 0.0) {
    return false;
  }
  ta_blink_sync(t, now);
  const double toggle = ta_blink_toggle(t, now);
  if (toggle == t->blink_seen) {
    return false;
  }
  t->blink_seen = toggle;
  return true;
}

double bk_textarea_next_blink(BKNode *n)
{
  TAData *t = TA(n);
  const double now = bk_time();
  if (!t) {
    return 0.0;
  }
  ta_blink_sync(t, now);
  return t->blink_t0 +
         (floor((now - t->blink_t0) / TA_CARET_BLINK_S) + 1.0) * TA_CARET_BLINK_S;
}

/* -- input -- */

static int col_at(const TAData *t, int line, float px)
{
  const int a = t->lines[line], b = line_end(t, line);
  float prev = 0.0f;
  int i = a;
  while (i < b) {
    int nx = i;
    BLI_str_cursor_step_utf8(t->text, t->len, &nx, STRCUR_DIR_NEXT, STRCUR_JUMP_NONE, true);
    const float w = ta_width(t, t->text + a, nx - a);
    if (px < (prev + w) * 0.5f) {
      return i;
    }
    prev = w;
    i = nx;
  }
  return b;
}

static int offset_at(BKNode *n, int x, int y)
{
  TAData *t = TA(n);
  const int line = BK_CLAMP((y - n->y - ta_ins(n, 0)) / ta_line_h(n) + t->scroll, 0,
                            t->nlines - 1);
  return col_at(t, line, (float)(x - n->x - ta_ins(n, 3)));
}

int BK_textarea_index_at(BKNode *n, int x, int y)
{
  const float saved = ta_font_begin(n);
  const int off = offset_at(n, x, y);
  bk_text_scale = saved;
  return off;
}

static float caret_x(const TAData *t, int off)
{
  const int line = caret_line_of(t, off);
  return ta_width(t, t->text + t->lines[line], off - t->lines[line]);
}

void BK_textarea_pos(BKNode *n, int offset, float *r_x, float *r_y, float *r_h)
{
  const TAData *t = TA(n);
  const float saved = ta_font_begin(n);
  offset = BK_CLAMP(offset, 0, t->len);
  const int row = line_of(t, offset); /* the glyph starts the continuation row at a soft break */
  *r_x = (float)(n->x + ta_ins(n, 3)) +
         ta_width(t, t->text + t->lines[row], offset - t->lines[row]);
  *r_y = (float)(n->y + ta_ins(n, 0) + (row - t->scroll) * ta_line_h(n));
  *r_h = (float)ta_line_h(n);
  bk_text_scale = saved;
}

/* Columns one '\t' occupies when measured, drawn and hit-tested (clamped to 1..16). */
void BK_textarea_set_tab_size(BKNode *n, int size)
{
  TAData *t = TA(n);
  const int next = BK_CLAMP(size, 1, 16);
  if (t->tab_size == next) {
    return;
  }
  t->tab_size = next;
  ta_reindex(n);
  {
    const float saved = ta_font_begin(n);
    t->want_x = caret_x(t, t->caret); /* keep vertical navigation on the same visual column */
    bk_text_scale = saved;
  }
  bk_relayout(n); /* natural height of a growing HTML field depends on the tab width too */
  bk_invalidate(n);
}

int BK_textarea_tab_size(BKNode *n)
{
  return TA(n)->tab_size;
}

static void move(TAData *t, int to, bool extend)
{
  if (extend) {
    if (t->anchor < 0) {
      t->anchor = t->caret;
    }
  }
  else {
    t->anchor = -1;
  }
  t->caret = BK_CLAMP(to, 0, t->len);
  t->caret_cont = false;
}

/* A vertical move or Home to `row`: when it lands on a soft row's start, the
 * caret stays on that continuation row instead of folding back to the row
 * above. Landing on the end of the previous row at the same offset (Up to row
 * 0's end) keeps the previous row. */
static void move_row(TAData *t, int row, int to, bool extend)
{
  move(t, to, extend);
  t->caret_cont = row > 0 && row < t->nlines && t->soft[row] && t->lines[row] == t->caret;
}

static bool delete_selection(BKNode *n)
{
  int a, b;
  if (!BK_textarea_selection(n, &a, &b)) {
    return false;
  }
  ta_edit_delete(n, a, b);
  TAR(n)->caret = a;
  TAR(n)->caret_cont = false;
  TAR(n)->anchor = -1;
  return true;
}

bool bk_textarea_delete_selection(BKNode *n)
{
  return delete_selection(n);
}

static bool ta_bar_shown(const BKNode *n, const TAData *t)
{
  /* Only the browser look draws the kit's own scroller; an explicit wrap on
   * the Blender look leaves the host's bar in charge and must not turn the
   * right edge into an invisible drag target. */
  return BK_HTML(n) && ta_wraps(n) && t->nlines > visible_lines(n);
}

static void ta_bar_rects(const BKNode *n, const TAData *t, BKRect *track, BKRect *thumb)
{
  const int pad = ta_bar_pad(), bw = ta_bar_w();
  const int top = n->y + pad, h = BK_MAX(1, n->h - 2 * pad), vis = visible_lines(n);
  *track = bk_rect(n->x + n->w - pad - bw, top, bw, h);
  const float f = (float)h / (float)BK_MAX(1, t->nlines);
  int th = BK_CLAMP((int)ceilf(f * (float)vis), BK_MIN(h, bk_iround(bk_hpx(10.0f))), h);
  const int ty = BK_CLAMP(top + (int)ceilf(f * (float)t->scroll), top, top + h - th);
  *thumb = bk_rect(track->xmin, ty, bw, th);
}

/* Scroll so the thumb follows the mouse at y (Blender's BUTTON_STATE_TEXTBOX_SCROLLING). */
static void ta_bar_to(BKNode *n, TAData *t, int y)
{
  const int pad = ta_bar_pad(), h = BK_MAX(1, n->h - 2 * pad);
  const int range = BK_MAX(0, t->nlines - visible_lines(n));
  const float k = BK_CLAMP((float)(y - n->y - pad) / (float)h, 0.0f, 1.0f);
  t->scroll = BK_CLAMP((int)(k * (float)range + 0.5f), 0, range);
  bk_invalidate(n);
}

static int ta_press(BKNode *n, BKEvent *e)
{
  BKContext *ctx = bk_ctx(n);
  if (ctx && ctx->focus != n) {
    bk_ime_commit(ctx); /* the composition stays in the field being left */
    if (ctx->focus && ctx->focus->cls->finish_edit) {
      ctx->focus->cls->finish_edit(ctx->focus, true);
    }
    ctx->focus = n;
  }
  TAData *t = TA(n);
  t->bar_drag = false;
  if (ta_bar_shown(n, t)) { /* on the scroller: scroll to the mouse */
    BKRect track, thumb;
    ta_bar_rects(n, t, &track, &thumb);
    if (e->x >= track.xmin - ta_bar_pad()) {
      t->bar_drag = true;
      ta_bar_to(n, t, e->y);
      return 1;
    }
  }
  move(t, offset_at(n, e->x, e->y), EV_SHIFT(e));
  t->want_x = caret_x(t, t->caret);
  bk_invalidate(n);
  return 1;
}

static int ta_dbl(BKNode *n, BKEvent *e)
{
  TAData *t = TA(n);
  int a, b;
  BLI_str_cursor_step_bounds_utf8(t->text, t->len, offset_at(n, e->x, e->y), &a, &b);
  t->anchor = a;
  t->caret = b;
  t->caret_cont = false;
  bk_invalidate(n);
  return 1;
}

static int ta_drag(BKNode *n, BKEvent *e)
{
  TAData *t = TA(n);
  if (t->bar_drag) {
    ta_bar_to(n, t, e->y);
    return 1;
  }
  if (t->anchor < 0) {
    t->anchor = t->caret;
  }
  t->caret = offset_at(n, e->x, e->y);
  t->caret_cont = false;
  BK_textarea_see(n, t->caret);
  return 1;
}

static int ta_wheel(BKNode *n, BKEvent *e)
{
  TAData *t = TA(n);
  const int ns = BK_CLAMP(t->scroll - 3 * e->delta, 0, BK_MAX(0, t->nlines - visible_lines(n)));
  if (ns != t->scroll) {
    t->scroll = ns;
    bk_invalidate(n);
    return 1;
  }
  return 0;
}

static int step(TAData *t, int pos, bool next, bool word)
{
  BLI_str_cursor_step_utf8(t->text, t->len, &pos, next ? STRCUR_DIR_NEXT : STRCUR_DIR_PREV,
                           word ? STRCUR_JUMP_DELIM : STRCUR_JUMP_NONE, true);
  return pos;
}

static int ta_key(BKNode *n, BKEvent *e)
{
  BKContext *ctx = bk_ctx(n);
  if (!ctx || ctx->focus != n || !NODE_ENABLED(n)) {
    return 0;
  }
  TAData *t = TA(n);
  const char *ks = e->keysym;
  const bool ctrl = EV_CTRL(e), shift = EV_SHIFT(e);
  int a, b;
  const bool sel = BK_textarea_selection(n, &a, &b);
  bool edited = false, keep_x = false;
  if (bk_keysym_is(ks, "Escape")) {
    ctx->focus = NULL;
    t->anchor = -1;
    bk_invalidate(n);
    return 1;
  }
  if (ctrl && bk_keysym_is(ks, "a")) {
    t->anchor = 0;
    t->caret = t->len;
    t->caret_cont = false;
  }
  else if (ctrl && (bk_keysym_is(ks, "c") || bk_keysym_is(ks, "x"))) {
    if (sel) {
      char *s = (char *)malloc((size_t)(b - a + 1));
      memcpy(s, t->text + a, (size_t)(b - a));
      s[b - a] = 0;
      bk_clipboard_set(ctx, s);
      free(s);
      if (bk_keysym_is(ks, "x")) {
        edited = delete_selection(n);
      }
    }
  }
  else if (ctrl && bk_keysym_is(ks, "v")) {
    char *clip = bk_clipboard_get(ctx);
    if (clip) {
      delete_selection(n);
      const int clen = (int)strlen(clip);
      ta_edit_insert(n, t->caret, clip, clen);
      t->caret += clen;
      free(clip);
      edited = true;
    }
  }
  else if (bk_keysym_is(ks, "Left") || bk_keysym_is(ks, "Right")) {
    const bool right = bk_keysym_is(ks, "Right");
    if (sel && !shift) {
      move(t, right ? b : a, false);
    }
    else {
      move(t, step(t, t->caret, right, ctrl), shift);
    }
  }
  else if (bk_keysym_is(ks, "Up") || bk_keysym_is(ks, "Down") || bk_keysym_is(ks, "Prior") ||
           bk_keysym_is(ks, "Next"))
  {
    const int line = caret_line_of(t, t->caret);
    int d = bk_keysym_is(ks, "Up") ? -1 : (bk_keysym_is(ks, "Down") ? 1 : 0);
    if (!d) {
      d = (bk_keysym_is(ks, "Prior") ? -1 : 1) * visible_lines(n);
    }
    const int target = BK_CLAMP(line + d, 0, t->nlines - 1);
    move_row(t, target, col_at(t, target, t->want_x), shift);
    keep_x = true;
  }
  else if (bk_keysym_is(ks, "Home")) {
    const int row = ctrl ? 0 : caret_line_of(t, t->caret);
    move_row(t, row, ctrl ? 0 : t->lines[row], shift);
  }
  else if (bk_keysym_is(ks, "End")) {
    const int line = caret_line_of(t, t->caret);
    move(t, ctrl ? t->len : line_end(t, line), shift);
  }
  else if (bk_keysym_is(ks, "BackSpace")) {
    if (!(edited = delete_selection(n)) && t->caret > 0) {
      const int start = step(t, t->caret, false, ctrl);
      ta_edit_delete(n, start, t->caret);
      t->caret = start;
      edited = true;
    }
  }
  else if (bk_keysym_is(ks, "Delete")) {
    if (!(edited = delete_selection(n)) && t->caret < t->len) {
      ta_edit_delete(n, t->caret, step(t, t->caret, true, ctrl));
      edited = true;
    }
  }
  else if (bk_keysym_is(ks, "Return") || bk_keysym_is(ks, "KP_Enter") ||
           bk_keysym_is(ks, "Tab") || (e->text && (unsigned char)e->text[0] >= 0x20 && !ctrl))
  {
    const char *ins = bk_keysym_is(ks, "Tab") ? "    " :
                      (bk_keysym_is(ks, "Return") || bk_keysym_is(ks, "KP_Enter")) ? "\n" :
                                                                                     e->text;
    delete_selection(n);
    const int insLen = (int)strlen(ins);
    ta_edit_insert(n, t->caret, ins, insLen);
    t->caret += insLen;
    t->anchor = -1;
    edited = true;
  }
  else {
    return 0;
  }
  if (!keep_x) {
    t->want_x = caret_x(t, t->caret);
  }
  if (edited) {
    ta_emit_change(n);
  }
  BK_textarea_see(n, t->caret);
  return 1;
}

static int ta_cursor(BKNode *n, int x, int y)
{
  return BK_CURSOR_TEXT;
}

static void ta_finish(BKNode *n, bool confirm)
{
  TA(n)->anchor = -1;
  bk_invalidate(n);
}

static void ta_measure(BKNode *n, int *rw, int *rh)
{
  *rw = 12 * bk_unit();
  *rh = n->rows * line_h() + bk_pad();
}

static void draw_line_spans(TAData *t, int a, int b, float x, const BKRect *line,
                            const uchar def[4]);
static void draw_caret_line(BKNode *n, int a, int b, float x, const BKRect *line,
                            const uchar def[4]);

/* Handlers that measure text, at the size it is drawn with. */
#define TA_SCALED(name, impl) \
  static int name(BKNode *n, BKEvent *e) \
  { \
    const float saved = ta_font_begin(n); \
    const int r = impl(n, e); \
    bk_text_scale = saved; \
    return r; \
  }
TA_SCALED(ta_press_s, ta_press)
TA_SCALED(ta_dbl_s, ta_dbl)
TA_SCALED(ta_drag_s, ta_drag)
TA_SCALED(ta_key_s, ta_key)

static int ta_set_num(BKNode *n, const char *key, double v)
{
  if (strcmp(key, "rows") == 0) {
    n->rows = (int)v;
    TA(n)->rows_set = true;
    bk_relayout(n);
    return 1;
  }
  if (strncmp(key, "pad_", 4) == 0 && key[4] && !key[5] && strchr("trbl", key[4])) { /* CSS padding, CSS px */
    TAR(n)->pad[strchr("trbl", key[4]) - "trbl"] = (float)v;
    n->nat_gen = 0;
    ta_reindex(n);
    bk_relayout(n);
    bk_invalidate(n);
    return 1;
  }
  if (strcmp(key, "max_h") == 0) { /* CSS px */
    TAR(n)->max_h = (float)v;
    n->nat_gen = 0;
    bk_relayout(n);
    return 1;
  }
  if (strcmp(key, "measure_w") == 0) { /* the width a following natural size is asked for (0: none) */
    TAR(n)->measure_w = (int)v;
    bk_stale(n); /* the cached natural size was for another width */
    return 1;
  }
  if (strcmp(key, "wrap") == 0) { /* 1: break long lines at the width; 0: no wrapping */
    TAData *t = TAR(n);
    const bool on = v != 0.0;
    const bool current = ta_wraps(n);
    if (!t->wrap_set || t->wrap != on) {
      t->wrap = on;
      t->wrap_set = true;
      if (current != on) {
        ta_reindex(n);
        bk_invalidate(n);
      }
    }
    return 1;
  }
  if (strcmp(key, "grow") == 0) { /* field-sizing: content: wrap at the width, height follows the lines */
    TAData *t = TAR(n);
    if (t->grow != (v != 0.0)) {
      t->grow = v != 0.0;
      ta_reindex(n);
      bk_relayout(n);
    }
    return 1;
  }
  return 0;
}

bool bk_textarea_html_measure(BKNode *n, int *rw, int *rh)
{
  /* Chrome: cols=20 -> 182px; rows (default 2) x 15px + 2px padding + 1px border */
  TAData *t = TAR(n);
  int rows = t->rows_set ? BK_MAX(1, n->rows) : 2;
  if (t->grow && t->measure_w > 0) { /* field-sizing: content, for the width the layout asks about */
    rows = BK_MAX(rows, ta_split(n, t, ta_wrap_px(n, t->measure_w), false));
  }
  *rw = bk_iround(bk_hpx(182.0f));
  const int ins = ta_ins(n, 0) + ta_ins(n, 2), lh = ta_line_h(n);
  if (t->grow && t->max_h > 0.0f) { /* whole lines only, as Blender's text box shows: a cut line is never half drawn */
    rows = BK_MIN(rows, BK_MAX(1, (bk_iround(bk_hpx(t->max_h)) - ins) / lh));
  }
  *rh = rows * lh + ins;
  return true;
}

void bk_textarea_html_draw(BKNode *n)
{
  TAData *t = TA(n);
  BKContext *ctx = bk_ctx(n);
  const bool focused = ctx && ctx->focus == n;
  const bool enabled = NODE_ENABLED(n), hover = enabled && bk_hovered(n);
  const float rad = bk_html_radius(n), bw = BK_MAX(1.0f, floorf(bk_hpx(1.0f)));
  float fill[4], border[4];
  if (!enabled) { /* lighten layer, translucent white, faded border */
    bk_argb(0x33A9A9A9u, fill);
    bk_html_box(n->x, n->y, n->w, n->h, rad, fill, NULL, 0);
  }
  const bool bare = (n->flags & NF_BARE) != 0; /* border: none, as for text fields */
  if (enabled && n->field_bg[3]) { /* the CSS background-color */
    for (int k = 0; k < 3; k++) {
      fill[k] = n->field_bg[k] / 255.0f;
    }
    fill[3] = n->field_bg[3] / 255.0f;
  }
  else {
    bk_argb(enabled ? 0xFFFFFFFFu : 0x99FFFFFFu, fill);
  }
  bk_argb(!enabled ? 0x4D767676u : (hover ? 0xFF4F4F4Fu : 0xFF767676u), border);
  if (!bare) {
    bk_html_box(n->x, n->y, n->w, n->h, rad, fill, border, bw);
  }
  if (focused && !bare) { /* the 2px focus ring, 1px outside */
    const float o = bk_hpx(1.0f);
    float ring[4];
    bk_argb(0xFF101010u, ring);
    bk_html_box(n->x - o, n->y - o, n->w + 2 * o, n->h + 2 * o, rad + o, NULL, ring,
                bk_hpx(2.0f));
  }
  static const uchar black[4] = {0, 0, 0, 255}, gray[4] = {0x54, 0x54, 0x54, 255},
                     white[4] = {255, 255, 255, 255};
  const uchar *tc = enabled ? (n->text_color[3] ? n->text_color : black) : gray;
  const int px = ta_ins(n, 3), py = ta_ins(n, 0), lh = ta_line_h(n);
  const int b = (int)bw;
  if (t->grow) { /* text is clipped inside the padding, as Blender's text box does: no half line at the edge */
    bk_clip_push(n->x + b, n->y + py, n->w - 2 * b, BK_MAX(1, n->h - py - ta_ins(n, 2)));
  }
  else {
    bk_clip_push(n->x + b, n->y + b, n->w - 2 * b, n->h - 2 * b);
  }
  t->scroll = BK_CLAMP(t->scroll, 0, BK_MAX(0, t->nlines - 1));
  if (ta_wraps(n)) { /* scrolled past the first line only as far as the last one shows */
    t->scroll = BK_MIN(t->scroll, BK_MAX(0, t->nlines - visible_lines(n)));
  }
  int sa = -1, sb = -1;
  const bool sel = BK_textarea_selection(n, &sa, &sb);
  const int caretLine = caret_line_of(t, t->caret);
  const float x0 = (float)(n->x + px);
  if (t->len == 0 && n->placeholder && n->placeholder[0] && !(focused && t->ime.len)) { /* ::placeholder, under the caret */
    static const uchar hint[4] = {0x75, 0x75, 0x75, 255};
    const BKRect first = bk_rect(n->x, n->y + py, n->w, lh);
    ta_draw_run(t, x0, bk_text_baseline(&first), n->placeholder, (int)strlen(n->placeholder), hint);
  }
  for (int line = t->scroll; line < t->nlines; line++) {
    const int y = n->y + py + (line - t->scroll) * lh;
    if (y > n->y + n->h) {
      break;
    }
    const int la = t->lines[line], lb = line_end(t, line);
    const BKRect lr = bk_rect(n->x, y, n->w, lh);
    if (focused && line == caretLine && t->ime.len) {
      draw_caret_line(n, la, lb, x0, &lr, tc);
    }
    else {
      draw_line_spans(t, la, lb, x0, &lr, tc);
    }
    if (sel && sa < lb + 1 && sb > la) { /* #3390ff behind white text */
      const int s0 = BK_MAX(sa, la), s1 = BK_MIN(sb, lb);
      const float sx = x0 + ta_width(t, t->text + la, s0 - la);
      float sw = ta_width(t, t->text + s0, s1 - s0);
      if (sb > lb && line_hard_end(t, line)) {
        sw += bk_font_size() * 0.4f; /* the newline */
      }
      float sc[4];
      bk_argb(0xFF3390FFu, sc);
      bk_fill_f(sx, (float)y, sw, (float)lh, sc);
      bk_clip_push((int)floorf(sx), y, (int)ceilf(sw) + 1, lh);
      ta_draw_run(t, x0, bk_text_baseline(&lr), t->text + la, lb - la, white);
      bk_clip_pop();
    }
    if (focused && !sel && line == caretLine) {
      const float cx = x0 + ta_width(t, t->text + la, t->caret - la) +
                       ta_ime_caret_offset(t, &t->ime);
      if (t->caret_style) {
        if (bk_textarea_caret_visible(n)) {
          const char *gs = NULL;
          int glen = 0;
          float cw = 0.0f;
          const bool glyph = ta_block_caret_glyph(t, lb, &gs, &glen, &cw);
          bk_fill(floorf(cx), (float)y, cw, (float)lh, bk_theme.cursor);
          if (glyph) {
            uchar bg[4];
            for (int k = 0; k < 4; k++) {
              bg[k] = (uchar)(fill[k] * 255.0f + 0.5f);
            }
            ta_draw_run(t, floorf(cx), bk_text_baseline(&lr), gs, glen, bg);
          }
        }
      }
      else {
        if (bk_textarea_caret_visible(n)) {
          bk_fill(floorf(cx), (float)y, bw, (float)lh, tc);
        }
      }
    }
    if (focused && line == caretLine) {
      bk_ime_set_candidate(&t->ime, n->x, y + lh + 1);
    }
  }
  bk_clip_pop();
  if (ta_bar_shown(n, t)) { /* Blender's text box scroller */
    BKRect track, thumb;
    t->scroll = BK_CLAMP(t->scroll, 0, BK_MAX(0, t->nlines - visible_lines(n)));
    ta_bar_rects(n, t, &track, &thumb);
    BKWCol w = bk_theme.scroll;
    if (hover || t->bar_drag) {
      bk_widget_active_color(&w);
    }
    bk_widget_scroll(&w, &track, &thumb, t->bar_drag);
  }
}

static void draw_line_spans(TAData *t, int a, int b, float x, const BKRect *line,
                            const uchar def[4])
{
  for (int i = 0; i < t->nspans; i++) { /* backgrounds first */
    const Span *s = &t->spans[i];
    const int s0 = BK_MAX(s->start, a), s1 = BK_MIN(s->end, b);
    if (s->has_bg && s1 > s0) {
      const float sx = x + ta_width(t, t->text + a, s0 - a);
      bk_fill_f(sx, (float)line->ymin, ta_width(t, t->text + s0, s1 - s0),
                (float)bk_rh(line), s->bg);
    }
  }
  const float base = bk_text_baseline(line);
  /* split [a, b) at span boundaries; later spans win */
  int pos = a;
  while (pos < b) {
    int next = b;
    const float *col = NULL;
    for (int i = 0; i < t->nspans; i++) {
      const Span *s = &t->spans[i];
      if (s->start <= pos && s->end > pos) {
        if (s->has_fg) {
          col = s->fg;
        }
        next = BK_MIN(next, s->end);
      }
      else if (s->start > pos) {
        next = BK_MIN(next, s->start);
      }
    }
    const float sx = x + ta_width(t, t->text + a, pos - a);
    if (col) {
      ta_draw_run_f(t, sx, base, t->text + pos, next - pos, col);
    }
    else {
      ta_draw_run(t, sx, base, t->text + pos, next - pos, def);
    }
    pos = next;
  }
}

/* The caret's line with an IME composition: the text before the caret, the composite underlined,
 * then the rest (spans keep colouring the text on either side). */
static void draw_caret_line(BKNode *n, int a, int b, float x, const BKRect *line,
                            const uchar def[4])
{
  TAData *t = TA(n);
  const BKImeComp *c = &t->ime;
  const float cx = x + ta_width(t, t->text + a, t->caret - a);
  draw_line_spans(t, a, t->caret, x, line, def);
  ta_draw_run(t, cx, bk_text_baseline(line), c->text, c->len, def);
  draw_line_spans(t, t->caret, b, cx + ta_width(t, c->text, c->len), line, def);
  ta_ime_draw_underline(t, c, cx, (float)line->ymax, (float)bk_rw(line), def);
}

static void ta_draw(BKNode *n)
{
  TAData *t = TA(n);
  BKContext *ctx = bk_ctx(n);
  const bool focused = ctx && ctx->focus == n;
  BKRect r = bk_node_rect(n);
  int st = NODE_ENABLED(n) ? (bk_hovered(n) ? ST_HOVER : 0) : ST_DISABLED;
  if (focused) {
    st = ST_SELECT;
  }
  BKWCol w;
  bk_widget_state(&w, &bk_theme.textfield, st);
  bk_widget_textbut(&w, &r, st, n->corners);
  const int p = bk_pad(), lh = line_h();
  bk_clip_push(n->x + 2, n->y + 2, n->w - 4, n->h - 4);
  t->scroll = BK_CLAMP(t->scroll, 0, BK_MAX(0, t->nlines - 1));
  int a = -1, b = -1;
  BK_textarea_selection(n, &a, &b);
  const int caretLine = caret_line_of(t, t->caret);
  const float x0 = (float)(n->x + p);
  for (int line = t->scroll; line < t->nlines; line++) {
    const int y = n->y + p / 2 + (line - t->scroll) * lh;
    if (y > n->y + n->h) {
      break;
    }
    const int la = t->lines[line], lb = line_end(t, line);
    if (a >= 0 && a < lb + 1 && b > la) { /* selection on this line */
      const int s0 = BK_MAX(a, la), s1 = BK_MIN(b, lb);
      const float sx = x0 + ta_width(t, t->text + la, s0 - la);
      float sw = ta_width(t, t->text + s0, s1 - s0);
      if (b > lb && line_hard_end(t, line)) {
        sw += bk_font_size() * 0.4f; /* the newline */
      }
      bk_fill(sx, (float)y, sw, (float)lh, bk_theme.selection);
    }
    const BKRect lr = bk_rect(n->x, y, n->w, lh);
    if (focused && line == caretLine && t->ime.len) {
      draw_caret_line(n, la, lb, x0, &lr, w.text);
    }
    else {
      draw_line_spans(t, la, lb, x0, &lr, w.text);
    }
    if (focused && line == caretLine) {
      const float cx = x0 + ta_width(t, t->text + la, t->caret - la) +
                       ta_ime_caret_offset(t, &t->ime);
      if (t->caret_style) {
        if (bk_textarea_caret_visible(n)) {
          const char *gs = NULL;
          int glen = 0;
          float cw = 0.0f;
          const bool glyph = ta_block_caret_glyph(t, lb, &gs, &glen, &cw);
          bk_fill(floorf(cx), (float)y + 1, cw, (float)lh - 2, bk_theme.cursor);
          if (glyph) {
            ta_draw_run(t, floorf(cx), bk_text_baseline(&lr), gs, glen, w.inner);
          }
        }
      }
      else {
        if (bk_textarea_caret_visible(n)) {
          bk_fill(floorf(cx), (float)y + 1, BK_MAX(1.0f, floorf(0.1f * bk_unit() + 0.5f)),
                  (float)lh - 2, bk_theme.cursor);
        }
      }
      bk_ime_set_candidate(&t->ime, n->x, y + lh + 1); /* the caret line's lower edge */
    }
  }
  bk_clip_pop();
}

const BKClass bk_cls_textarea = {.name = "textarea", .a11y_role = BK_ROLE_MULTILINE_TEXT_INPUT,
                                 .flags = CLS_INTERACTIVE | CLS_DRAGS,
                                 .cursor = BK_CURSOR_TEXT,
                                 .init = ta_init,
                                 .free_ext = ta_free,
                                 .measure = ta_measure,
                                 .draw = ta_draw,
                                 .press = ta_press_s,
                                 .dbl = ta_dbl_s,
                                 .drag = ta_drag_s,
                                 .wheel = ta_wheel,
                                 .key = ta_key_s,
                                 .set_num = ta_set_num,
                                 .cursor_at = ta_cursor,
                                 .finish_edit = ta_finish,
                                 .view = ta_view,
                                 .set_view = ta_set_view};
