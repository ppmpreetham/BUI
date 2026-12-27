/* Input methods: the kit's IME model (Blender's wmIMEData handling for text buttons) driven by
 * synthetic composition events, the way a window host feeds it. No real IME is needed.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "BUI_kit.h"
#include "GPU_raster.h"

static int g_fail = 0;
#define CHECK(c) \
  do { \
    if (!(c)) { \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      g_fail = 1; \
    } \
  } while (0)

enum { W = 320, H = 260 };

static BKContext *g_ctx;
static BuiRaster *g_raster;
static int g_take_keys = 0;
static BKNode *g_free_on_view;
static int g_freed_on_view;

/* A raw-key binding that acts on the key (Tk bind, a host shortcut). */
static void host_emit(void *data, BKNode *node, int kind, void *ref, double a, double b)
{
  (void)data;
  (void)ref;
  (void)a;
  (void)b;
  if (kind == BK_EV_KEY && g_take_keys) {
    BK_key_taken(g_ctx);
  }
  if (kind == BK_EV_VIEW && node == g_free_on_view) { /* a view listener removes the field */
    g_free_on_view = NULL;
    g_freed_on_view = 1;
    BK_node_free(node);
  }
}

static void draw(void)
{
  BK_render(g_ctx, g_raster, W, H, 1);
}

static void click(BKNode *n, int fx)
{
  int r[4];
  BK_node_rect(n, r);
  const int x = r[0] + r[2] * fx / 100, y = r[1] + r[3] / 2;
  BK_press(g_ctx, x, y, 0);
  BK_release(g_ctx, x, y, 0);
  draw();
}

static void ime(int type, const char *result, const char *composite, int cursor, int s0, int s1)
{
  BKImeEvent e = {result, composite, cursor, s0, s1};
  BK_ime_event(g_ctx, type, &e);
  draw();
}

static uint32_t checksum(void)
{
  const uint32_t *p = BUI_raster_pixels(g_raster);
  uint32_t h = 2166136261u;
  for (int i = 0; i < W * H; i++) {
    h = (h ^ p[i]) * 16777619u;
  }
  return h;
}

int main(void)
{
  BKNode *col = BK_node_new("column");
  BKNode *text = BK_node_new("text");
  BK_set_str(text, "value", "ab");
  BKNode *num = BK_node_new("number");
  BKNode *pass = BK_node_new("text");
  BK_set_str(pass, "value", "secret");
  BK_set_str(pass, "mask", "*");
  BKNode *area = BK_node_new("textarea");
  BK_set_str(area, "value", "hello");
  BK_node_add(col, text, -1);
  BK_node_add(col, num, -1);
  BK_node_add(col, pass, -1);
  BK_node_add(col, area, -1);
  BK_set_num(area, "events", 1); /* raw keys are offered to the binding first */
  g_ctx = BK_context_new(col);
  BKHost host = {0};
  host.emit = host_emit;
  BK_context_set_host(g_ctx, &host);
  g_raster = BUI_raster_create(W, H);
  draw();

  BKImeState s;
  /* nothing is being edited: the IME stays off and the host has nothing to tell the platform */
  CHECK(BK_ime_state(g_ctx, &s) == 0 && !s.enabled);

  /* -- a text field -------------------------------------------------------------------- */
  click(text, 95);
  CHECK(BK_ime_state(g_ctx, &s) == 1);
  CHECK(s.enabled && s.restart);
  int r[4];
  BK_node_rect(text, r);
  CHECK(s.y == r[1] + r[3] + 1);                    /* just below the field (Blender: y - 4) */
  CHECK(s.x > r[0] && s.x < r[0] + r[2]);           /* at the caret, 5px to its right */
  CHECK(BK_ime_state(g_ctx, &s) == 0);              /* unchanged until the caret moves */
  const int x0 = s.x;
  const uint32_t before = checksum();

  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  CHECK(BK_ime_composing(g_ctx) == 1);
  ime(BK_IME_COMPOSITION, "", "\xE3\x81\xAB\xE3\x81\xBB", 6, 0, 6); /* "にほ", all converting */
  CHECK(checksum() != before);                      /* the composite is drawn, underlined */
  CHECK(BK_ime_state(g_ctx, &s) == 1 && s.enabled && !s.restart);
  CHECK(s.x > x0);                                  /* the candidate window follows the caret */

  /* typed text and Escape belong to the IME while it composes */
  BK_key(g_ctx, "z", "z", 0);
  BK_key(g_ctx, "", "Escape", 0);
  CHECK(BK_ime_composing(g_ctx) == 1);
  CHECK(BK_ime_state(g_ctx, &s) == 0 && s.enabled);

  /* the result is typed in, the composite is gone */
  ime(BK_IME_COMPOSITION, "\xE6\x97\xA5\xE6\x9C\xAC", "", -1, -1, -1); /* "日本" */
  ime(BK_IME_COMPOSITION_END, "", "", -1, -1, -1);
  CHECK(BK_ime_composing(g_ctx) == 0);
  BK_key(g_ctx, "", "Return", 0);
  CHECK(strcmp(BK_get_str(text, "value"), "ab\xE6\x97\xA5\xE6\x9C\xAC") == 0);
  CHECK(BK_ime_state(g_ctx, &s) == 1 && !s.enabled); /* editing ended: the IME is off again */

  /* -- a composition that is still going when the edit ends is kept ----------------------- */
  click(text, 95);
  BK_ime_state(g_ctx, &s);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "", "\xE3\x81\x82", 3, -1, -1); /* "あ" */
  click(area, 50);                                        /* a click outside */
  CHECK(strcmp(BK_get_str(text, "value"), "ab\xE6\x97\xA5\xE6\x9C\xAC\xE3\x81\x82") == 0);

  /* -- a text area ------------------------------------------------------------------------ */
  CHECK(BK_ime_state(g_ctx, &s) == 1 && s.enabled && s.restart); /* another field took over */
  BK_textarea_set_selection(area, 0, 2); /* a selection is replaced when composing starts */
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  CHECK(strcmp(BK_get_str(area, "value"), "llo") == 0);
  ime(BK_IME_COMPOSITION, "\xE7\xAA\x93", "", -1, -1, -1); /* "窓" */
  ime(BK_IME_COMPOSITION_END, "", "", -1, -1, -1);
  CHECK(strstr(BK_get_str(area, "value"), "\xE7\xAA\x93") != NULL);

  /* -- committed text is text, never a key name --------------------------------------------- */
  /* A pinyin IME commits the raw letters it was given: "left", "end", "return" must be typed in,
   * not move the caret, jump to the end or confirm the edit. */
  click(text, 95);
  BK_ime_state(g_ctx, &s);
  char before_text[64]; /* a copy: the node's own string changes as it is edited */
  snprintf(before_text, sizeof(before_text), "%s", BK_get_str(text, "edit"));
  char want[64];
  snprintf(want, sizeof(want), "%sleft", before_text);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "left", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION_END, "", "", -1, -1, -1);
  CHECK(strcmp(BK_get_str(text, "edit"), want) == 0);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "Return", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION_END, "", "", -1, -1, -1);
  CHECK(BK_get_num(text, "editing") == 1); /* "Return" did not confirm the edit */
  snprintf(want, sizeof(want), "%sleftReturn", before_text);
  CHECK(strcmp(BK_get_str(text, "edit"), want) == 0);
  /* a composition left going when another field takes over is typed in as text as well */
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "", "BackSpace", 9, -1, -1);
  click(area, 50);
  snprintf(want, sizeof(want), "%sleftReturnBackSpace", before_text);
  CHECK(strcmp(BK_get_str(text, "value"), want) == 0);

  /* -- fields that take no IME ------------------------------------------------------------- */
  click(num, 50); /* Blender's textedit_ime_begin skips number buttons */
  BK_ime_state(g_ctx, &s);
  CHECK(!s.enabled);
  BK_key(g_ctx, "", "Escape", 0);
  click(pass, 50); /* a password never shows its composition */
  BK_ime_state(g_ctx, &s);
  CHECK(!s.enabled);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1); /* ignored */
  CHECK(BK_ime_composing(g_ctx) == 0);

  /* -- turning the IME off commits the preedit and leaves no stale composition ------------ */
  BK_textarea_set_ime_enabled(area, 1); /* make sure it starts enabled */
  BK_set_str(area, "value", "base");
  click(area, 95); /* focus with the caret after the text (one click: not a double-click) */
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "", "\xE3\x81\x8B", 3, -1, -1); /* "か" */
  CHECK(BK_ime_composing(g_ctx) == 1);
  BK_textarea_set_ime_enabled(area, 0);
  CHECK(BK_ime_composing(g_ctx) == 0);
  BK_ime_state(g_ctx, &s);
  CHECK(!s.enabled);
  CHECK(strcmp(BK_get_str(area, "value"), "base\xE3\x81\x8B") == 0); /* typed in, not dropped */
  BK_textarea_set_ime_enabled(area, 1);
  BK_ime_state(g_ctx, &s);
  CHECK(s.enabled && !BK_ime_composing(g_ctx));
  BK_key(g_ctx, "x", "x", 0); /* plain keys reach the field again */
  CHECK(strcmp(BK_get_str(area, "value"), "base\xE3\x81\x8Bx") == 0);
  /* an empty composition must not leave the composing flag behind either */
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  BK_textarea_set_ime_enabled(area, 0);
  BK_textarea_set_ime_enabled(area, 1);
  CHECK(!BK_ime_composing(g_ctx));
  BK_key(g_ctx, "", "Escape", 0); /* Escape belongs to the editor, not a stale IME composition */
  CHECK(strcmp(BK_get_str(area, "value"), "base\xE3\x81\x8Bx") == 0);

  /* -- a direct commit is its own undo group, apart from the typing around it ----------- */
  BK_set_str(area, "value", "base");
  BK_textarea_set_ime_enabled(area, 1);
  click(area, 50);
  BK_textarea_set_caret(area, 4);
  BK_key(g_ctx, "x", "x", 0);
  CHECK(strcmp(BK_get_str(area, "value"), "basex") == 0);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "", "\xE3\x81\x8B", 3, -1, -1); /* "か" */
  BK_textarea_set_ime_enabled(area, 0);
  CHECK(strcmp(BK_get_str(area, "value"), "basex\xE3\x81\x8B") == 0);
  CHECK(BK_undo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "basex") == 0); /* not merged into the typing */
  CHECK(BK_redo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "basex\xE3\x81\x8B") == 0);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1); /* leave nothing composing */
  BK_textarea_set_ime_enabled(area, 0);

  /* -- a raw-key binding that takes the key cannot swallow the disable commit ------------- */
  BK_set_str(area, "value", "base");
  BK_textarea_set_ime_enabled(area, 1);
  click(area, 50); /* not a double click on the previous one */
  BK_textarea_set_caret(area, 4);
  BK_ime_state(g_ctx, &s); /* the host now sees this field */
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "", "\xE3\x81\x8B", 3, -1, -1); /* "か" */
  g_take_keys = 1; /* every raw key is acted on before widgets see it */
  BK_textarea_set_ime_enabled(area, 0);
  g_take_keys = 0;
  CHECK(strcmp(BK_get_str(area, "value"), "base\xE3\x81\x8B") == 0); /* typed in anyway */
  CHECK(BK_undo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "base") == 0); /* the commit is one undo step */
  CHECK(BK_redo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "base\xE3\x81\x8B") == 0);

  /* -- disable then enable before the host polls: the host still has to end the old IME --- */
  BK_textarea_set_ime_enabled(area, 1);
  click(area, 60); /* not a double click either */
  BK_textarea_set_caret(area, (int)strlen(BK_get_str(area, "value")));
  BK_ime_state(g_ctx, &s);
  draw();
  BK_ime_state(g_ctx, &s);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "", "\xE3\x81\x82", 3, -1, -1); /* "あ" */
  BK_textarea_set_ime_enabled(area, 0);
  BK_textarea_set_ime_enabled(area, 1);
  CHECK(BK_ime_state(g_ctx, &s) == 1);
  CHECK(s.enabled && s.restart); /* the pending end became a restart */
  CHECK(strcmp(BK_get_str(area, "value"), "base\xE3\x81\x8B\xE3\x81\x82") == 0);
  draw();
  BK_ime_state(g_ctx, &s);
  CHECK(!s.restart);
  CHECK(BK_ime_state(g_ctx, &s) == 0); /* consumed once: no repeated end */

  /* -- selection removed at composition start is part of the commit's undo step ----------- */
  BK_set_str(area, "value", "abcd");
  BK_textarea_set_ime_enabled(area, 1);
  click(area, 50);
  BK_ime_state(g_ctx, &s);
  int u0 = BK_undo_depth(g_ctx, NULL);
  BK_textarea_set_selection(area, 1, 3);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  CHECK(strcmp(BK_get_str(area, "value"), "ad") == 0);
  ime(BK_IME_COMPOSITION, "", "x", 1, -1, -1);
  BK_textarea_set_ime_enabled(area, 0);
  CHECK(strcmp(BK_get_str(area, "value"), "axd") == 0);
  CHECK(BK_undo_depth(g_ctx, NULL) == u0 + 1); /* one step: the selection removal and the commit */
  CHECK(BK_undo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "abcd") == 0);
  CHECK(BK_redo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "axd") == 0);
  /* typing after the composition starts its own undo group */
  BK_textarea_set_ime_enabled(area, 1);
  BK_textarea_set_caret(area, 3);
  BK_key(g_ctx, "q", "q", 0);
  CHECK(strcmp(BK_get_str(area, "value"), "axdq") == 0);
  CHECK(BK_undo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "axd") == 0);
  CHECK(BK_undo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "abcd") == 0);
  /* typing before the composition is a separate step from the composition itself */
  BK_set_str(area, "value", "ab");
  BK_textarea_set_ime_enabled(area, 1);
  click(area, 55);
  BK_ime_state(g_ctx, &s);
  BK_textarea_set_caret(area, 2);
  BK_key(g_ctx, "z", "z", 0);
  CHECK(strcmp(BK_get_str(area, "value"), "abz") == 0);
  BK_textarea_set_selection(area, 1, 2);
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  CHECK(strcmp(BK_get_str(area, "value"), "az") == 0);
  ime(BK_IME_COMPOSITION, "", "y", 1, -1, -1);
  BK_textarea_set_ime_enabled(area, 0);
  CHECK(strcmp(BK_get_str(area, "value"), "ayz") == 0);
  CHECK(BK_undo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "abz") == 0); /* composition undone, typing stays */
  CHECK(BK_undo(g_ctx) == 1);
  CHECK(strcmp(BK_get_str(area, "value"), "ab") == 0); /* the typing before is its own step */

  /* -- a view listener that frees the field during the disable commit ---------------------- */
  BK_set_str(area, "value", "base");
  BK_textarea_set_ime_enabled(area, 1);
  click(area, 50);
  BK_textarea_set_caret(area, 4);
  BK_set_num(area, "viewevents", 1);
  draw(); /* the current view fractions are the baseline */
  ime(BK_IME_COMPOSITION_START, "", "", -1, -1, -1);
  ime(BK_IME_COMPOSITION, "", "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl", 23, -1, -1);
  g_free_on_view = area;
  g_freed_on_view = 0;
  BK_textarea_set_ime_enabled(area, 0); /* commit, then the view notification frees the field */
  CHECK(g_freed_on_view == 1);

  BUI_raster_free(g_raster);
  BK_context_free(g_ctx);
  BK_node_free(col);
  if (!g_fail) {
    printf("ime ok\n");
  }
  return g_fail;
}
