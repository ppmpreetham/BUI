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
  float want_x;      /* column memory for Up/Down */
  int scroll;        /* first visible line */
  int *lines;        /* visual line start offsets */
  uchar *soft;       /* soft[i]: line i continues line i-1 (wrapped, no newline between) */
  int nlines, caplines;
  bool grow;     /* "grow": wraps at the width, and is sized by its lines (field-sizing: content) */
  bool nowrap;   /* "wrap" 0: the browser look's wrap="off", one visual line per line */
  int wrapped_px, wrapped_h; /* the wrap width (0: none) and node height the lines were made for */
  bool bar_drag;            /* the scrollbar's thumb is being dragged */
  float pad[4];             /* CSS padding (top, right, bottom, left, CSS px) of a growing field */
  float max_h;              /* CSS max-height in CSS px of a growing field (0: none) */
  int measure_w; /* a width to measure the natural height at (0: the node's own) */
  Span *spans;
  int nspans;
  bool rows_set; /* "rows" was given (the browser look defaults to 2) */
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
  if (BK_HTML(n)) {
    bk_text_scale = (n->font_scale > 0.0f ? n->font_scale : 1.0f) * BK_HTML_SCALE();
    bk_html_text_scale = bk_text_scale;
  }
  return saved;
}

/* Grow the line index without losing the old blocks if either allocation fails. */
static bool ta_lines_reserve(TAData *t, int need)
{
  if (need <= t->caplines) {
    return true;
  }
  int cap = t->caplines ? t->caplines : 64;
  while (cap < need) {
    if (cap > 0x3fffffff) {
      return false;
    }
    cap *= 2;
  }
  int *lines = (int *)realloc(t->lines, sizeof(int) * (size_t)cap);
  if (!lines) {
    return false; /* keep the old blocks */
  }
  t->lines = lines; /* old contents are preserved by realloc; caplines still covers them */
  uchar *soft = (uchar *)realloc(t->soft, (size_t)cap);
  if (!soft) {
    return false; /* keep the old soft block and caplines */
  }
  t->soft = soft;
  t->caplines = cap;
  return true;
}

/* The text as visual lines: one per '\n'-separated line, and for wrap_px > 0 each of those broken
 * where it passes wrap_px (after the last space that fits, else inside the word). With store, the
 * line starts (and whether each continues the line before) are kept. Returns false if the line index
 * could not grow; *r_count is otherwise the line count. */
static bool ta_split(BKNode *n, TAData *t, int wrap_px, bool store, int *r_count)
{
  const float saved = ta_font_begin(n);
  int count = 0;
  int a = 0;
  bool ok = true;
  for (;;) {
    int b = a;
    while (b < t->len && t->text[b] != '\n') {
      b++;
    }
    int start = a;
    for (;;) {
      int end = b;
      if (wrap_px > 0 && b > start && bk_text_width(t->text + start, b - start, false) > (float)wrap_px) {
        int i = start, after_space = -1;
        while (i < b) {
          int nx = i;
          BLI_str_cursor_step_utf8(t->text, t->len, &nx, STRCUR_DIR_NEXT, STRCUR_JUMP_NONE, true);
          if (i > start && bk_text_width(t->text + start, nx - start, false) > (float)wrap_px) {
            break;
          }
          if (t->text[i] == ' ') {
            after_space = nx;
          }
          i = nx;
        }
        end = (i < b && after_space > start) ? after_space : i;
      }
      if (store) {
        if (!ta_lines_reserve(t, count + 1)) {
          ok = false;
          goto done;
        }
        t->lines[count] = start;
        t->soft[count] = start != a;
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
done:
  bk_text_scale = saved;
  if (r_count) {
    *r_count = count;
  }
  return ok;
}

/* Whether long lines break at the width: a growing field's do, and the browser look's do unless
 * wrap="off" (Chrome's <textarea> is white-space: pre-wrap); Blender's text box keeps its lines. */
static bool ta_wraps(const BKNode *n)
{
  const TAData *t = TAR(n);
  return t->grow || (BK_HTML(n) && !t->nowrap);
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

static bool ta_reindex(BKNode *n)
{
  TAData *t = TAR(n);
  const int wrap = ta_wrap_px(n, n->w);
  int count = 0;
  if (!ta_split(n, t, wrap, true, &count)) {
    goto failed;
  }
  if (wrap > 0 && n->h > 0 && count > visible_lines(n)) {
    /* the scroller takes its width from the text */
    if (!ta_split(n, t, BK_MAX(1, wrap - ta_bar_w() - ta_bar_pad()), true, &count)) {
      goto failed;
    }
  }
  t->wrapped_px = wrap;
  t->wrapped_h = n->h;
  t->nlines = count;
  return true;

failed:
  /* Keep drawing/input safe without the full line index; wrapped_px = -1 asks ta_sync to retry. */
  t->wrapped_px = -1;
  t->wrapped_h = -1;
  if (t->lines && t->soft && t->caplines > 0) {
    t->lines[0] = 0;
    t->soft[0] = 0;
    t->nlines = 1;
  }
  else {
    t->nlines = 0;
  }
  return false;
}

/* The data, with the lines wrapped for the node's current width (and look: "html" can come later). */
static TAData *ta_sync(const BKNode *n)
{
  TAData *t = TAR(n);
  const int wrap = ta_wrap_px(n, n->w);
  if (wrap != t->wrapped_px || (wrap > 0 && t->wrapped_h != n->h)) {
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

static void ta_init(BKNode *n)
{
  TAData *t = (TAData *)calloc(1, sizeof(TAData));
  t->cap = 64;
  t->text = (char *)calloc(1, (size_t)t->cap);
  t->anchor = -1;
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

static bool ta_reserve(TAData *t, int need)
{
  if (need <= t->cap) {
    return true;
  }
  const int cap = need + 64;
  char *p = (char *)realloc(t->text, (size_t)cap);
  if (!p) {
    return false; /* keep the old buffer and length intact */
  }
  t->text = p;
  t->cap = cap;
  return true;
}

static bool ta_insert_raw_len(TAData *t, int off, const char *s, int n)
{
  if (n <= 0) {
    return true;
  }
  char *own = NULL;
  if (ta_owns_ptr(t, s)) { /* the buffer moves below: copy the source first */
    own = (char *)malloc((size_t)n);
    if (!own) {
      return false; /* leave the text untouched */
    }
    memcpy(own, s, (size_t)n);
    s = own;
  }
  if (!ta_reserve(t, t->len + n + 1)) {
    free(own);
    return false;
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
  return true;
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

/* Rebuild the line starts after `removed` bytes at `start` became `inserted` bytes. Only the hard
 * lines the edit touched are split again and every later line start moves by the length delta, so a
 * keystroke in a multi-megabyte file costs the edited line instead of the file. Wrapped text keeps
 * the full split: a wrap can move lines around. Allocation failure falls back to the full reindex,
 * which has its own failure state; the text itself is already edited. */
static void ta_reindex_edit(BKNode *n, int start, int removed, int inserted)
{
  TAData *t = TAR(n);
  const int wrap = ta_wrap_px(n, n->w);
  if (wrap != t->wrapped_px || wrap > 0 || t->nlines <= 0 || t->caplines <= 0) {
    ta_reindex(n);
    return;
  }
  const int old_len = t->len - inserted + removed;
  const int delta = inserted - removed;
  if (start < 0) start = 0;
  if (start > old_len) start = old_len;
  int old_end = start + removed;
  if (old_end > old_len) old_end = old_len;

  /* The hard line holding `start` ... */
  int hb = line_of(t, start);
  while (hb > 0 && t->soft[hb]) hb--;
  /* ... through the hard line the old range ended in. A deletion that took a
   * newline merges the next line in, so the end offset itself names the line
   * that has to be split again. */
  int last_pos = removed > 0 ? old_end : start;
  if (last_pos < 0) last_pos = 0;
  if (last_pos > old_len) last_pos = old_len;
  int he = line_of(t, last_pos);
  while (he + 1 < t->nlines && t->soft[he + 1]) he++;

  const int block_start = t->lines[hb];
  int block_end_old = old_len;
  if (he + 1 < t->nlines) {
    block_end_old = t->lines[he + 1] - 1; /* the '\n' before the next hard line */
  }
  const int block_end_new = block_end_old + delta;

  int cap = 8, count = 0;
  int *starts = (int *)malloc(sizeof(int) * (size_t)cap);
  if (!starts) {
    ta_reindex(n);
    return;
  }
  int a = block_start;
  for (;;) {
    if (count == cap) {
      int *grown;
      if (cap > 0x3fffffff / 2 || !(grown = (int *)realloc(starts, sizeof(int) * (size_t)(cap * 2)))) {
        free(starts);
        ta_reindex(n); /* out of memory: full reindex or its failure state keeps drawing safe */
        return;
      }
      starts = grown;
      cap *= 2;
    }
    starts[count++] = a;
    int b = a;
    while (b < block_end_new && t->text[b] != '\n') b++;
    if (b >= block_end_new) break;
    a = b + 1;
  }

  const int tail = t->nlines - (he + 1);
  const int new_total = hb + count + tail;
  if (!ta_lines_reserve(t, new_total)) {
    free(starts);
    ta_reindex(n);
    return;
  }
  for (int i = he + 1; i < t->nlines; i++) {
    t->lines[i] += delta;
  }
  if (tail > 0) {
    memmove(&t->lines[hb + count], &t->lines[he + 1], sizeof(int) * (size_t)tail);
    memmove(&t->soft[hb + count], &t->soft[he + 1], (size_t)tail);
  }
  for (int i = 0; i < count; i++) {
    t->lines[hb + i] = starts[i];
    t->soft[hb + i] = 0;
  }
  t->nlines = new_total;
  free(starts);
}

/* Undoable key edits: record the snapshot before the bytes move, then update the line index.
 * False when the snapshot allocation fails: the caller leaves text, caret and history alone. */
static bool ta_edit_delete(BKNode *n, int a, int b)
{
  TAData *t = TAR(n);
  if (b <= a) {
    return true;
  }
  if (bk_undo_record_checked(n, 1) == BK_UNDO_FAILED) {
    return false;
  }
  ta_delete_raw(t, a, b);
  ta_reindex_edit(n, a, b - a, 0);
  return true;
}

static bool ta_edit_insert(BKNode *n, int off, const char *s, int len)
{
  TAData *t = TAR(n);
  if (len <= 0) {
    return true;
  }
  char *own = NULL;
  if (ta_owns_ptr(t, s)) { /* snapshot a borrowed slice before the buffer can move */
    own = (char *)malloc((size_t)len);
    if (!own) {
      return false;
    }
    memcpy(own, s, (size_t)len);
    s = own;
  }
  if (!ta_reserve(t, t->len + len + 1)) {
    free(own);
    return false; /* out of memory: leave text, caret and history unchanged */
  }
  if (bk_undo_record_checked(n, 1) == BK_UNDO_FAILED) {
    free(own);
    return false; /* snapshot allocation failed: leave text, caret and history unchanged */
  }
  const bool ok = ta_insert_raw_len(t, off, s, len);
  free(own);
  if (!ok) {
    return false;
  }
  ta_reindex_edit(n, off, 0, len);
  return true;
}

void BK_textarea_insert(BKNode *n, int off, const char *text)
{
  TAData *t = TA(n);
  const char *s = text ? text : "";
  const int len = (int)strlen(s);
  if (len <= 0) {
    return;
  }
  off = BK_CLAMP(off, 0, t->len);
  if (!ta_insert_raw_len(t, off, s, len)) {
    return; /* out of memory: leave text, caret and line index unchanged */
  }
  if (t->caret >= off) {
    t->caret += len;
  }
  t->anchor = -1;
  bk_undo_forget_redo(n); /* silent edit: cached redo snapshots for this node are stale */
  ta_reindex_edit(n, off, 0, len);
  bk_invalidate(n);
}

void BK_textarea_delete(BKNode *n, int a, int b)
{
  TAData *t = TA(n);
  a = BK_CLAMP(a, 0, t->len);
  b = BK_CLAMP(b, a, t->len);
  if (b <= a) {
    return;
  }
  ta_delete_raw(t, a, b);
  if (t->caret > a) {
    t->caret = BK_MAX(a, t->caret - (b - a));
  }
  t->anchor = -1;
  bk_undo_forget_redo(n); /* silent edit: cached redo snapshots for this node are stale */
  ta_reindex_edit(n, a, b - a, 0);
  bk_invalidate(n);
}

/* Replace [start, end) with `len` bytes of `text` as one undo step, with the change reported to
 * the host. Only that range is edited (the line index follows it incrementally), and a host-driven
 * call records its own undo group even outside input dispatch. */
int BK_textarea_replace(BKNode *n, int start, int end, const char *text, int len)
{
  TAData *t = TA(n);
  const int old_len = t->len;
  start = BK_CLAMP(start, 0, old_len);
  end = BK_CLAMP(end, start, old_len);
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
    return 0; /* same bytes: no change, no undo step */
  }
  char *own = NULL;
  if (len > 0 && ta_owns_ptr(t, text)) { /* the buffer moves below: snapshot the source first */
    own = (char *)malloc((size_t)len);
    if (!own) {
      return 0;
    }
    memcpy(own, text, (size_t)len);
    text = own;
  }
  if (!ta_reserve(t, old_len - (end - start) + len + 1)) {
    free(own);
    return 0; /* out of memory: leave text, caret, history and line index unchanged */
  }
  if (bk_undo_record_force(n, 3) == BK_UNDO_FAILED) {
    free(own);
    return 0; /* snapshot allocation failed: leave text, caret, history and line index unchanged */
  }
  if (end > start) {
    ta_delete_raw(t, start, end);
  }
  if (len > 0) {
    ta_insert_raw_len(t, start, text, len); /* capacity was reserved above */
  }
  free(own);
  if (t->caret >= end) {
    t->caret += len - (end - start);
  }
  else if (t->caret > start) {
    t->caret = start + len;
  }
  t->anchor = -1;
  ta_reindex_edit(n, start, end - start, len);
  bk_invalidate(n);
  if (t->grow) {
    bk_relayout(n); /* a growing field's natural height and parent layout follow its lines */
  }
  bk_emit(n, BK_EV_CHANGE, NULL, t->caret, 0);
  return 1;
}

const char *BK_textarea_text(BKNode *n)
{
  return TA(n)->text;
}

int BK_textarea_length(BKNode *n)
{
  return TA(n)->len;
}

int BK_textarea_caret_line(BKNode *n)
{
  TAData *t = TA(n);
  return line_of(t, BK_CLAMP(t->caret, 0, t->len));
}

int BK_textarea_caret(BKNode *n)
{
  return TA(n)->caret;
}

void BK_textarea_set_caret(BKNode *n, int off)
{
  TA(n)->caret = BK_CLAMP(off, 0, TA(n)->len);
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
  const int line = line_of(t, BK_CLAMP(off, 0, t->len)), vis = visible_lines(n);
  if (line < t->scroll) {
    t->scroll = line;
  }
  else if (line >= t->scroll + vis) {
    t->scroll = line - vis + 1;
  }
  bk_invalidate(n);
}

/* How many visual-line slots a prospective value needs at the node's current size. */
static int ta_line_need(BKNode *n, TAData *t, const char *next, int next_len)
{
  const int wrap = ta_wrap_px(n, n->w);
  char *old_text = t->text;
  const int old_len = t->len;
  t->text = (char *)next;
  t->len = next_len;
  int count = 0;
  ta_split(n, t, wrap, false, &count);
  if (wrap > 0 && n->h > 0 && count > visible_lines(n)) {
    ta_split(n, t, BK_MAX(1, wrap - ta_bar_w() - ta_bar_pad()), false, &count);
  }
  t->text = old_text;
  t->len = old_len;
  return count;
}

/* Set/get the whole text through the generic "value" property. Only the differing middle range is
 * edited (common prefix/suffix stay in place), so a full-value write costs the change, not the
 * file; the line index follows the edited range incrementally as well. */
int bk_textarea_set_text(BKNode *n, const char *s)
{
  TAData *t = TA(n);
  const char *src = s ? s : "";
  const int next_len = (int)strlen(src);
  /* "s" may alias t->text (e.g. BK_get_str); copy before the old buffer is cleared. */
  char *next = (char *)malloc((size_t)next_len + 1);
  if (!next) {
    return 0; /* keep the old text and cursor intact */
  }
  memcpy(next, src, (size_t)next_len + 1);
  const int need_lines = ta_line_need(n, t, next, next_len);
  if (!ta_reserve(t, next_len + 1) || !ta_lines_reserve(t, need_lines)) {
    free(next);
    return 0; /* keep the old text, line index and cursor intact */
  }
  int p = 0;
  while (p < t->len && p < next_len && t->text[p] == next[p]) {
    p++;
  }
  int q = 0;
  while (q < t->len - p && q < next_len - p &&
         t->text[t->len - 1 - q] == next[next_len - 1 - q]) {
    q++;
  }
  const int old_mid = t->len - p - q;
  const int new_mid = next_len - p - q;
  if (old_mid > 0 || new_mid > 0) {
    if (bk_undo_record_checked(n, 3) == BK_UNDO_FAILED) {
      free(next);
      return 0; /* snapshot allocation failed: keep the old text, cursor and history */
    }
    if (old_mid > 0) {
      ta_delete_raw(t, p, p + old_mid);
    }
    if (new_mid > 0) {
      ta_insert_raw_len(t, p, next + p, new_mid); /* capacity was reserved above */
    }
  }
  free(next);
  t->nspans = 0;
  t->caret = BK_MIN(t->caret, t->len);
  t->anchor = -1;
  if (old_mid > 0 || new_mid > 0) {
    ta_reindex_edit(n, p, old_mid, new_mid);
  }
  bk_invalidate(n);
  return 1;
}

const char *bk_textarea_text(BKNode *n)
{
  return TA(n)->text;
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
    const float w = bk_text_width(t->text + a, nx - a, false);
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
  const int line = line_of(t, off);
  return bk_text_width(t->text + t->lines[line], off - t->lines[line], false);
}

/* Cache the caret column for Up/Down. Retry a degraded line index first; if rebuilding still
 * fails, keep the last good column instead of measuring from the start of the text. */
static void ta_want_x(BKNode *n, TAData *t)
{
  ta_sync(n);
  if (t->wrapped_px >= 0) {
    t->want_x = caret_x(t, t->caret);
  }
}

void BK_textarea_pos(BKNode *n, int offset, float *r_x, float *r_y, float *r_h)
{
  const TAData *t = TA(n);
  const float saved = ta_font_begin(n);
  offset = BK_CLAMP(offset, 0, t->len);
  *r_x = (float)(n->x + ta_ins(n, 3)) + caret_x(t, offset);
  *r_y = (float)(n->y + ta_ins(n, 0) + (line_of(t, offset) - t->scroll) * ta_line_h(n));
  *r_h = (float)ta_line_h(n);
  bk_text_scale = saved;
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
}

static bool delete_selection(BKNode *n)
{
  int a, b;
  if (!BK_textarea_selection(n, &a, &b)) {
    return false;
  }
  if (!ta_edit_delete(n, a, b)) {
    return false; /* snapshot allocation failed: selection, text and history stay */
  }
  TAR(n)->caret = a;
  TAR(n)->anchor = -1;
  return true;
}

bool bk_textarea_delete_selection(BKNode *n)
{
  return delete_selection(n);
}

static bool ta_bar_shown(const BKNode *n, const TAData *t)
{
  return ta_wraps(n) && t->nlines > visible_lines(n);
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
  ta_want_x(n, t);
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
      const int add = (int)strlen(clip);
      const int removed = sel ? b - a : 0;
      if (!ta_reserve(t, t->len - removed + add + 1)) {
        free(clip);
        return 1; /* out of memory: leave text, selection, history and scroll unchanged */
      }
      if (bk_undo_record_checked(n, 1) == BK_UNDO_FAILED) {
        free(clip);
        return 1; /* snapshot allocation failed: leave text, selection, history and scroll unchanged */
      }
      if (sel) {
        ta_delete_raw(t, a, b);
        ta_reindex_edit(n, a, b - a, 0);
        t->caret = a;
        t->anchor = -1;
      }
      if (ta_edit_insert(n, t->caret, clip, add)) {
        t->caret += add;
      }
      t->anchor = -1;
      edited = true;
      free(clip);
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
    const int line = line_of(t, t->caret);
    int d = bk_keysym_is(ks, "Up") ? -1 : (bk_keysym_is(ks, "Down") ? 1 : 0);
    if (!d) {
      d = (bk_keysym_is(ks, "Prior") ? -1 : 1) * visible_lines(n);
    }
    const int target = BK_CLAMP(line + d, 0, t->nlines - 1);
    move(t, col_at(t, target, t->want_x), shift);
    keep_x = true;
  }
  else if (bk_keysym_is(ks, "Home")) {
    move(t, ctrl ? 0 : t->lines[line_of(t, t->caret)], shift);
  }
  else if (bk_keysym_is(ks, "End")) {
    const int line = line_of(t, t->caret);
    /* on a wrapped line the end is before the break, or the caret would show on the next line */
    const int end = line_end(t, line) - (line + 1 < t->nlines && t->soft[line + 1] && line_end(t, line) > t->lines[line] ? 1 : 0);
    move(t, ctrl ? t->len : end, shift);
  }
  else if (bk_keysym_is(ks, "BackSpace")) {
    if (sel) {
      edited = delete_selection(n); /* a failed selection removal leaves the key edit undone */
    }
    else if (t->caret > 0) {
      const int start = step(t, t->caret, false, ctrl);
      if (ta_edit_delete(n, start, t->caret)) {
        t->caret = start;
        edited = true;
      }
    }
  }
  else if (bk_keysym_is(ks, "Delete")) {
    if (sel) {
      edited = delete_selection(n); /* a failed selection removal leaves the key edit undone */
    }
    else if (t->caret < t->len) {
      if (ta_edit_delete(n, t->caret, step(t, t->caret, true, ctrl))) {
        edited = true;
      }
    }
  }
  else if (bk_keysym_is(ks, "Return") || bk_keysym_is(ks, "KP_Enter") ||
           bk_keysym_is(ks, "Tab") || (e->text && (unsigned char)e->text[0] >= 0x20 && !ctrl))
  {
    const char *ins = bk_keysym_is(ks, "Tab") ? "    " :
                      (bk_keysym_is(ks, "Return") || bk_keysym_is(ks, "KP_Enter")) ? "\n" :
                                                                                     e->text;
    const int add = (int)strlen(ins);
    const int removed = sel ? b - a : 0;
    if (!ta_reserve(t, t->len - removed + add + 1)) {
      return 1; /* out of memory: leave text, selection and undo history unchanged */
    }
    if (bk_undo_record_checked(n, 1) == BK_UNDO_FAILED) {
      return 1; /* snapshot allocation failed: leave text, selection and undo history unchanged */
    }
    if (sel) {
      ta_delete_raw(t, a, b);
      ta_reindex_edit(n, a, b - a, 0);
      t->caret = a;
    }
    if (ta_edit_insert(n, t->caret, ins, add)) {
      t->caret += add;
    }
    t->anchor = -1;
    edited = true;
  }
  else {
    return 0;
  }
  if (!keep_x) {
    ta_want_x(n, t);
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
  if (strcmp(key, "wrap") == 0) { /* 0: the browser look's wrap="off" */
    TAData *t = TAR(n);
    if (t->nowrap != (v == 0.0)) {
      t->nowrap = v == 0.0;
      ta_reindex(n);
      bk_invalidate(n);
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
    int count = 0;
    ta_split(n, t, ta_wrap_px(n, t->measure_w), false, &count);
    rows = BK_MAX(rows, count);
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
  const float x0 = (float)(n->x + px);
  if (t->len == 0 && n->placeholder && n->placeholder[0] && !(focused && t->ime.len)) { /* ::placeholder, under the caret */
    static const uchar hint[4] = {0x75, 0x75, 0x75, 255};
    const BKRect first = bk_rect(n->x, n->y + py, n->w, lh);
    bk_text(x0, bk_text_baseline(&first), n->placeholder, (int)strlen(n->placeholder), hint, false);
  }
  for (int line = t->scroll; line < t->nlines; line++) {
    const int y = n->y + py + (line - t->scroll) * lh;
    if (y > n->y + n->h) {
      break;
    }
    const int la = t->lines[line], lb = line_end(t, line);
    const BKRect lr = bk_rect(n->x, y, n->w, lh);
    if (focused && t->ime.len && t->caret >= la && t->caret <= lb) {
      draw_caret_line(n, la, lb, x0, &lr, tc);
    }
    else {
      draw_line_spans(t, la, lb, x0, &lr, tc);
    }
    if (sel && sa < lb + 1 && sb > la) { /* #3390ff behind white text */
      const int s0 = BK_MAX(sa, la), s1 = BK_MIN(sb, lb);
      const float sx = x0 + bk_text_width(t->text + la, s0 - la, false);
      float sw = bk_text_width(t->text + s0, s1 - s0, false);
      if (sb > lb && line_hard_end(t, line)) {
        sw += bk_font_size() * 0.4f; /* the newline */
      }
      float sc[4];
      bk_argb(0xFF3390FFu, sc);
      bk_fill_f(sx, (float)y, sw, (float)lh, sc);
      bk_clip_push((int)floorf(sx), y, (int)ceilf(sw) + 1, lh);
      bk_text(x0, bk_text_baseline(&lr), t->text + la, lb - la, white, false);
      bk_clip_pop();
    }
    if (focused && !sel && t->caret >= la && t->caret <= lb) {
      const float cx = x0 + bk_text_width(t->text + la, t->caret - la, false) +
                       bk_ime_caret_offset(&t->ime, false);
      bk_fill(floorf(cx), (float)y, bw, (float)lh, tc);
    }
    if (focused && t->caret >= la && t->caret <= lb) {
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
      const float sx = x + bk_text_width(t->text + a, s0 - a, false);
      bk_fill_f(sx, (float)line->ymin, bk_text_width(t->text + s0, s1 - s0, false),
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
    const float sx = x + bk_text_width(t->text + a, pos - a, false);
    if (col) {
      bk_text_f(sx, base, t->text + pos, next - pos, col, false);
    }
    else {
      bk_text(sx, base, t->text + pos, next - pos, def, false);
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
  const float cx = x + bk_text_width(t->text + a, t->caret - a, false);
  draw_line_spans(t, a, t->caret, x, line, def);
  bk_text(cx, bk_text_baseline(line), c->text, c->len, def, false);
  draw_line_spans(t, t->caret, b, cx + bk_text_width(c->text, c->len, false), line, def);
  bk_ime_draw_underline(c, cx, (float)line->ymax, (float)bk_rw(line), def, false);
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
  const float x0 = (float)(n->x + p);
  for (int line = t->scroll; line < t->nlines; line++) {
    const int y = n->y + p / 2 + (line - t->scroll) * lh;
    if (y > n->y + n->h) {
      break;
    }
    const int la = t->lines[line], lb = line_end(t, line);
    if (a >= 0 && a < lb + 1 && b > la) { /* selection on this line */
      const int s0 = BK_MAX(a, la), s1 = BK_MIN(b, lb);
      const float sx = x0 + bk_text_width(t->text + la, s0 - la, false);
      float sw = bk_text_width(t->text + s0, s1 - s0, false);
      if (b > lb && line_hard_end(t, line)) {
        sw += bk_font_size() * 0.4f; /* the newline */
      }
      bk_fill(sx, (float)y, sw, (float)lh, bk_theme.selection);
    }
    const BKRect lr = bk_rect(n->x, y, n->w, lh);
    if (focused && t->ime.len && t->caret >= la && t->caret <= lb) {
      draw_caret_line(n, la, lb, x0, &lr, w.text);
    }
    else {
      draw_line_spans(t, la, lb, x0, &lr, w.text);
    }
    if (focused && t->caret >= la && t->caret <= lb) {
      const float cx = x0 + bk_text_width(t->text + la, t->caret - la, false) +
                       bk_ime_caret_offset(&t->ime, false);
      bk_fill(floorf(cx), (float)y + 1, BK_MAX(1.0f, floorf(0.1f * bk_unit() + 0.5f)),
              (float)lh - 2, bk_theme.cursor);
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
