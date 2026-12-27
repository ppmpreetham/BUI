/* Text area programmatic edits share the undo stack with typing.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
#include <string.h>

#include "BUI_kit.h"
#include "GPU_raster.h"

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <unistd.h>
#endif

static void sleep_ms(int ms)
{
#ifdef _WIN32
  Sleep((DWORD)ms);
#else
  usleep((useconds_t)ms * 1000);
#endif
}

static int g_fail = 0;
#define CHECK(c) \
  do { \
    if (!(c)) { \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
      g_fail = 1; \
    } \
  } while (0)

static BKContext *g_ctx;
static BKNode *g_area;
static BKNode *g_grow;
static BKNode *g_other;
static BKNode *g_check;
static BKNode *g_swatch;
static const float g_red[4] = {1.0f, 0.0f, 0.0f, 1.0f};
static int g_normalize;
static int g_reenter;
static int g_reenter_undo;
static int g_reenter_redo;
static int g_disable_other;
static BKNode *g_ux;
static BKNode *g_uy;
static BKNode *g_uz;
static int g_disable_y;
static const char *g_wheel_text;

static void on_emit(void *data, BKNode *node, int kind, void *ref, double a, double b)
{
  (void)data;
  (void)a;
  (void)b;
  if (kind == BK_EV_CHANGE && node == g_area) {
    if (g_normalize) {
      g_normalize = 0;
      BK_set_str(g_area, "value", "B"); /* same interaction as the typed edit */
      return;
    }
    if (g_reenter) {
      g_reenter = 0;
      g_reenter_undo = BK_undo(g_ctx);
      g_reenter_redo = BK_redo(g_ctx);
      return;
    }
    if (g_disable_other) {
      g_disable_other = 0;
      BK_set_num(g_other, "enabled", 0);
      return;
    }
  }
  if (kind == BK_EV_CHANGE && node == g_ux && g_disable_y &&
      BK_get_num(g_ux, "value") == 0.0) {
    g_disable_y = 0;
    BK_set_num(g_uy, "enabled", 0); /* compacts history during replay */
    return;
  }
  if (kind == BK_EV_WHEEL && g_wheel_text) {
    BK_set_str(g_area, "value", g_wheel_text);
    return;
  }
  if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F5")) {
    BK_set_str(g_area, "value", "programmatic");
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F6")) {
    BK_set_str(g_grow, "value", "short");
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F7")) {
    g_reenter = 1;
    BK_set_str(g_area, "value", "reentrant");
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F9")) {
    const char *cur = BK_get_str(g_area, "value");
    if (cur[0]) {
      BK_set_str(g_area, "value", cur + 1); /* self-alias suffix: must copy before edit */
    }
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F10")) {
    BK_set_str(g_other, "value", "A2");
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F11")) {
    BK_set_str(g_area, "value", "B2");
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F12")) {
    BK_set_num(g_check, "set_value", 1.0);
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F13")) {
    BK_set_color(g_swatch, "set_value", g_red);
    BK_key_taken(g_ctx);
  }
  else if (kind == BK_EV_KEYRELEASE && ref && strstr((const char *)ref, "F8")) {
    BK_set_str(g_area, "value", "release");
  }
  else if (kind == BK_EV_KEY && ref && strstr((const char *)ref, "F14")) {
    /* X/Z/X/Y/X in one interaction: interleaving keeps every entry. */
    BK_set_num(g_ux, "set_value", 1.0);
    BK_set_num(g_uz, "set_value", 1.0);
    BK_set_num(g_ux, "set_value", 0.0);
    BK_set_num(g_uy, "set_value", 1.0);
    BK_set_num(g_ux, "set_value", 2.0);
    BK_key_taken(g_ctx);
  }
}

int main(void)
{
  BKNode *root = BK_node_new("column");
  BK_set_num(root, "events", 1);
  g_area = BK_node_new("textarea");
  BK_set_str(g_area, "value", "original");
  BK_node_add(root, g_area, -1);

  g_other = BK_node_new("textarea");
  BK_set_str(g_other, "value", "A0");
  BK_node_add(root, g_other, -1);

  g_check = BK_node_new("checkbox");
  BK_node_add(root, g_check, -1);
  g_swatch = BK_node_new("swatch");
  BK_node_add(root, g_swatch, -1);
  g_ux = BK_node_new("number");
  BK_node_add(root, g_ux, -1);
  g_uy = BK_node_new("number");
  BK_node_add(root, g_uy, -1);
  g_uz = BK_node_new("number");
  BK_node_add(root, g_uz, -1);

  g_grow = BK_node_new("textarea");
  BK_set_num(g_grow, "html", 1);
  BK_set_num(g_grow, "grow", 1);
  BK_set_num(g_grow, "rows", 1);
  BK_set_num(g_grow, "measure_w", 1000);
  BK_set_str(g_grow, "value", "one\ntwo\nthree");
  BK_node_add(root, g_grow, -1);

  g_ctx = BK_context_new(root);
  BKHost host = {0};
  host.emit = on_emit;
  BK_context_set_host(g_ctx, &host);
  BK_set_num(g_area, "events", 1); /* raw wheel events reach the host callback */
  BuiRaster *raster = BUI_raster_create(320, 400);
  BK_render(g_ctx, raster, 320, 400, 1);
  BK_focus_node(g_ctx, g_area);

  int depth = 0, redo = 0;
  BK_key(g_ctx, "", "F5", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmatic") == 0);
  CHECK(BK_undo_depth(g_ctx, &redo) == 1 && redo == 0);

  /* Setting the same text again must not add an undo step. */
  BK_key(g_ctx, "", "F5", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmatic") == 0);
  CHECK(BK_undo_depth(g_ctx, &redo) == 1 && redo == 0);

  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "original") == 0);
  CHECK(BK_redo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmatic") == 0);

  /* Typing, then a programmatic replacement: undo leaves the replacement in the redo branch. */
  BK_textarea_set_caret(g_area, (int)strlen(BK_get_str(g_area, "value")));
  BK_key(g_ctx, "a", "a", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmatica") == 0);
  BK_key(g_ctx, "", "F5", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmatic") == 0);
  depth = BK_undo_depth(g_ctx, &redo);
  CHECK(depth == 3 && redo == 0);

  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmatica") == 0);
  depth = BK_undo_depth(g_ctx, &redo);
  CHECK(depth == 2 && redo == 1);

  /* New typing is a fresh step: it drops the stale redo branch and cannot merge into earlier typing. */
  BK_textarea_set_caret(g_area, (int)strlen(BK_get_str(g_area, "value")));
  BK_key(g_ctx, "x", "x", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmaticax") == 0);
  depth = BK_undo_depth(g_ctx, &redo);
  CHECK(depth == 3 && redo == 0);
  CHECK(BK_redo(g_ctx) == 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmaticax") == 0);

  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmatica") == 0);
  CHECK(BK_redo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmaticax") == 0);

  /* Undoing a growing HTML field's value must refresh its cached natural height. */
  int nat_full[2], nat_short[2], nat_undo[2];
  BK_node_natural(g_grow, nat_full);
  BK_key(g_ctx, "", "F6", 0);
  CHECK(strcmp(BK_get_str(g_grow, "value"), "short") == 0);
  BK_node_natural(g_grow, nat_short);
  CHECK(nat_short[1] < nat_full[1]);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_grow, "value"), "one\ntwo\nthree") == 0);
  BK_node_natural(g_grow, nat_undo);
  CHECK(nat_undo[1] == nat_full[1]);

  /* A replacement in the same interaction as typing is its own entry, so undo can stop at B. */
  g_normalize = 1;
  BK_textarea_set_caret(g_area, (int)strlen(BK_get_str(g_area, "value")));
  BK_key(g_ctx, "a", "a", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "B") == 0);
  BK_textarea_set_caret(g_area, (int)strlen(BK_get_str(g_area, "value")));
  BK_key(g_ctx, "x", "x", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "Bx") == 0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "B") == 0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmaticax") == 0);

  /* Key-release callbacks run in an input scope too, so their edits are undoable. */
  BK_key_release(g_ctx, "F8", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "release") == 0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmaticax") == 0);

  /* History compaction during replay must still commit the replayed entry. */
  const int before_depth = BK_undo_depth(g_ctx, &redo);
  BK_key(g_ctx, "", "F10", 0); /* g_other -> A2 */
  BK_key(g_ctx, "", "F11", 0); /* g_area -> B2 */
  CHECK(strcmp(BK_get_str(g_area, "value"), "B2") == 0);
  g_disable_other = 1;
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "programmaticax") == 0);
  depth = BK_undo_depth(g_ctx, &redo);
  CHECK(depth == before_depth && redo == 1);
  CHECK(BK_redo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "B2") == 0);
  depth = BK_undo_depth(g_ctx, &redo);
  CHECK(depth == before_depth + 1 && redo == 0);

  /* A replay callback cannot start nested undo/redo on the same context. */
  BK_key(g_ctx, "", "F7", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "reentrant") == 0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(g_reenter_undo == 0 && g_reenter_redo == 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "B2") == 0);

  /* A value pointer into the textarea's own buffer may be passed back to the setter. */
  BK_key(g_ctx, "", "F9", 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "2") == 0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "B2") == 0);
  const char *cur = BK_get_str(g_area, "value");
  char copy[64];
  snprintf(copy, sizeof(copy), "%s", cur);
  BK_set_str(g_area, "value", cur); /* same-content self-alias must not clear the field */
  CHECK(strcmp(BK_get_str(g_area, "value"), copy) == 0);

  /* Numeric and color entries also restore their redo values. */
  BK_key(g_ctx, "", "F12", 0);
  CHECK(BK_get_num(g_check, "value") == 1.0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(BK_get_num(g_check, "value") == 0.0);
  CHECK(BK_redo(g_ctx) != 0);
  CHECK(BK_get_num(g_check, "value") == 1.0);

  BK_key(g_ctx, "", "F13", 0);
  float c[4];
  CHECK(BK_get_color(g_swatch, "value", c) && c[0] == 1.0f && c[1] == 0.0f && c[2] == 0.0f && c[3] == 1.0f);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(BK_get_color(g_swatch, "value", c) && c[0] == 1.0f && c[1] == 1.0f && c[2] == 1.0f && c[3] == 1.0f);
  CHECK(BK_redo(g_ctx) != 0);
  CHECK(BK_get_color(g_swatch, "value", c) && c[0] == 1.0f && c[1] == 0.0f && c[2] == 0.0f && c[3] == 1.0f);

  /* A replay callback that removes another entry must still locate the replayed one by identity;
   * two entries with equal values cannot be told apart by value. */
  BK_key(g_ctx, "", "F14", 0);
  CHECK(BK_get_num(g_ux, "value") == 2.0);
  CHECK(BK_get_num(g_uz, "value") == 1.0);
  CHECK(BK_get_num(g_uy, "value") == 1.0);
  g_disable_y = 1; /* only on the undo's X=0 */
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(g_disable_y == 0);
  CHECK(BK_get_num(g_ux, "value") == 0.0);
  CHECK(BK_undo_depth(g_ctx, &redo) > 0); /* surviving entries stay on the undo side */
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(BK_get_num(g_uz, "value") == 0.0);

  /* Wheel gestures separated by a pause are separate undo steps; frames close in time coalesce. */
  int wr[4];
  BK_node_rect(g_area, wr);
  const int wx = wr[0] + wr[2] / 2, wy = wr[1] + wr[3] / 2;
  BK_set_str(g_area, "value", "wheel-base"); /* outside input: not an undo step */
  const int wheel_depth = BK_undo_depth(g_ctx, &redo);
  g_wheel_text = "wheel-1";
  BK_wheel(g_ctx, wx, wy, 1, 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-1") == 0);
  CHECK(BK_undo_depth(g_ctx, &redo) == wheel_depth + 1);
  sleep_ms(350);
  g_wheel_text = "wheel-2";
  BK_wheel(g_ctx, wx, wy, 1, 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-2") == 0);
  CHECK(BK_undo_depth(g_ctx, &redo) == wheel_depth + 2); /* a new gesture, not coalesced */
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-1") == 0); /* undoes only the second gesture */
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-base") == 0);

  BK_set_str(g_area, "value", "wheel-base2");
  sleep_ms(350);
  g_wheel_text = "frame-a";
  BK_wheel(g_ctx, wx, wy, 1, 0);
  g_wheel_text = "frame-b";
  BK_wheel(g_ctx, wx, wy, 1, 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "frame-b") == 0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-base2") == 0); /* one gesture, one step */

  /* An intervening input interaction breaks the wheel gesture even within the gap. */
  BK_set_str(g_area, "value", "wheel-base3");
  sleep_ms(350);
  g_wheel_text = "wheel-a";
  BK_wheel(g_ctx, wx, wy, 1, 0);
  BK_key(g_ctx, "", "Left", 0); /* another interaction, not a wheel frame */
  g_wheel_text = "wheel-b";
  BK_wheel(g_ctx, wx, wy, 1, 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-b") == 0);
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-a") == 0); /* only the second gesture */
  CHECK(BK_undo(g_ctx) != 0);
  CHECK(strcmp(BK_get_str(g_area, "value"), "wheel-base3") == 0);

  BUI_raster_free(raster);
  BK_context_free(g_ctx);
  BK_node_free(root);
  return g_fail ? 1 : 0;
}