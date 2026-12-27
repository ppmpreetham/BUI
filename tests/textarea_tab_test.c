/* Text area tab width affects caret positions and hit-testing.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdio.h>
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

int main(void)
{
  BKNode *root = BK_node_new("column");
  BKNode *area = BK_node_new("textarea");
  BK_set_num(area, "rows", 5);
  BK_set_str(area, "value", "\tab");
  BK_node_add(root, area, -1);

  BKNode *grow = BK_node_new("textarea");
  BK_set_num(grow, "html", 1);
  BK_set_num(grow, "grow", 1);
  BK_set_num(grow, "rows", 1);
  BK_set_str(grow, "value", "\t\t");
  BK_node_add(root, grow, -1);

  BKContext *ctx = BK_context_new(root);
  BuiRaster *raster = BUI_raster_create(W, H);
  BK_render(ctx, raster, W, H, 1);

  CHECK(BK_textarea_tab_size(area) == 4);

  float x0, x1, y, h;
  BK_textarea_pos(area, 0, &x0, &y, &h);
  BK_textarea_set_tab_size(area, 2);
  BK_textarea_pos(area, 1, &x1, &y, &h);
  const float gap2 = x1 - x0;
  CHECK(gap2 > 0.0f);

  BK_textarea_set_tab_size(area, 8);
  BK_textarea_pos(area, 1, &x1, &y, &h);
  const float gap8 = x1 - x0;
  CHECK(gap8 > gap2 * 3.5f && gap8 < gap2 * 4.5f);

  const int cy = (int)(y + h * 0.5f);
  const float mid = x0 + gap8 * 0.5f;
  CHECK(BK_textarea_index_at(area, (int)(mid - gap8 * 0.1f), cy) == 0);
  CHECK(BK_textarea_index_at(area, (int)(mid + gap8 * 0.1f), cy) == 1);

  BK_set_str(area, "value", "a\tb");
  BK_textarea_set_tab_size(area, 4);
  float xa, xb;
  BK_textarea_pos(area, 1, &xa, &y, &h);
  BK_textarea_pos(area, 2, &xb, &y, &h);
  const float gap4 = xb - xa;
  CHECK(gap4 > 0.0f);
  BK_textarea_set_tab_size(area, 8);
  BK_textarea_pos(area, 2, &xb, &y, &h);
  const float gapAfterText = xb - xa;
  CHECK(gapAfterText > gap4 * 1.5f && gapAfterText < gap4 * 2.5f);

  BK_textarea_set_tab_size(area, 0);
  CHECK(BK_textarea_tab_size(area) == 2);
  BK_textarea_set_tab_size(area, 99);
  CHECK(BK_textarea_tab_size(area) == 8);

  /* A tab expands to the next tab stop, not a fixed width: 'a\tb\tc' aligns on columns. */
  BK_set_str(area, "value", "a\tb");
  BK_textarea_set_tab_size(area, 4);
  float t1x, t2x, ty, th;
  BK_textarea_pos(area, 1, &t1x, &ty, &th);
  BK_textarea_pos(area, 2, &t2x, &ty, &th);
  const float tab_at1 = t2x - t1x; /* column 1 -> stop 4: 3 columns */
  BK_set_str(area, "value", "ab\tc");
  BK_textarea_set_tab_size(area, 4);
  BK_textarea_pos(area, 2, &t1x, &ty, &th);
  BK_textarea_pos(area, 3, &t2x, &ty, &th);
  const float tab_at2 = t2x - t1x; /* column 2 -> stop 4: 2 columns */
  CHECK(tab_at1 > tab_at2 * 1.3f && tab_at1 < tab_at2 * 1.7f);

  /* At size 2 a tab in column 0 spans two columns and a tab in column 1 spans one. */
  BK_textarea_set_tab_size(area, 2);
  BK_set_str(area, "value", "\tb");
  BK_textarea_pos(area, 0, &t1x, &ty, &th);
  BK_textarea_pos(area, 1, &t2x, &ty, &th);
  const float tab_col0 = t2x - t1x;
  BK_set_str(area, "value", "a\tb");
  BK_textarea_pos(area, 1, &t1x, &ty, &th);
  BK_textarea_pos(area, 2, &t2x, &ty, &th);
  const float tab_col1 = t2x - t1x;
  CHECK(tab_col0 > tab_col1 * 1.8f && tab_col0 < tab_col1 * 2.2f);

  /* A growing HTML field's cached natural height must follow its tab width. */
  BK_textarea_set_tab_size(grow, 1);
  float gx0, gx1, gy, gh;
  BK_textarea_pos(grow, 0, &gx0, &gy, &gh);
  BK_textarea_pos(grow, 1, &gx1, &gy, &gh);
  const int tab1 = (int)(gx1 - gx0);
  CHECK(tab1 > 0);
  BK_set_num(grow, "measure_w", (double)(2 * tab1 + 12)); /* room for two 1-column tabs, not two 8-column tabs */
  int nat1[2], nat8[2];
  BK_node_natural(grow, nat1);
  BK_textarea_set_tab_size(grow, 8);
  BK_node_natural(grow, nat8);
  CHECK(nat8[1] > nat1[1]);

  /* Vertical navigation remembers the caret column in the new tab width. */
  BK_set_str(area, "value", "\tX\n\tY");
  BK_textarea_set_tab_size(area, 2);
  BK_textarea_set_caret(area, 0);
  BK_focus_node(ctx, area);
  BK_key(ctx, "", "Right", 0);
  CHECK(BK_textarea_caret(area) == 1);
  BK_textarea_set_tab_size(area, 8);
  BK_key(ctx, "", "Down", 0);
  CHECK(BK_textarea_caret(area) >= 4); /* after the second line's tab, not inside it */

  BK_context_free(ctx);
  BUI_raster_free(raster);
  BK_node_free(root);
  return g_fail ? 1 : 0;
}
