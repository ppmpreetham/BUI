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
  CHECK(BK_textarea_tab_size(area) == 1);
  BK_textarea_set_tab_size(area, 99);
  CHECK(BK_textarea_tab_size(area) == 16);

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
  CHECK(BK_textarea_caret(area) == 4); /* after the second line's tab, not inside it */

  /* -- delta undo: host replacements, aliasing and non-recorded edits ------------------- */
  {
    BKNode *uroot = BK_node_new("column");
    BKNode *u = BK_node_new("textarea");
    BK_node_add(uroot, u, -1);
    BKContext *uc = BK_context_new(uroot);
    int redo = 0;
    BK_set_str(u, "value", "abc");
    CHECK(BK_undo_depth(uc, &redo) == 0);
    CHECK(BK_textarea_replace(u, 0, 1, "Z", 1) == 1);
    CHECK(strcmp(BK_textarea_text(u), "Zbc") == 0);
    CHECK(BK_undo_depth(uc, &redo) == 1); /* recorded outside input dispatch */
    CHECK(BK_undo(uc) == 1 && strcmp(BK_textarea_text(u), "abc") == 0);
    CHECK(BK_redo(uc) == 1 && strcmp(BK_textarea_text(u), "Zbc") == 0);
    /* two host-driven replacements are two undo steps */
    CHECK(BK_textarea_replace(u, 3, 3, "1", 1) == 1);
    CHECK(BK_textarea_replace(u, 4, 4, "2", 1) == 1);
    CHECK(strcmp(BK_textarea_text(u), "Zbc12") == 0);
    CHECK(BK_undo(uc) == 1 && strcmp(BK_textarea_text(u), "Zbc1") == 0);
    /* a replacement input borrowing the textarea buffer is snapshotted first */
    BK_set_str(u, "value", "abcdef");
    CHECK(BK_textarea_replace(u, 0, 1, BK_textarea_text(u) + 2, 2) == 1);
    CHECK(strcmp(BK_textarea_text(u), "cdbcdef") == 0);
    /* embedded NUL bytes are refused and leave the text alone */
    CHECK(BK_textarea_replace(u, 0, 0, "A\0B", 3) == 0);
    CHECK(strcmp(BK_textarea_text(u), "cdbcdef") == 0);
    /* a non-recorded programmatic insert drops stale deltas rather than replaying them */
    BK_set_str(u, "value", "abc");
    CHECK(BK_textarea_replace(u, 0, 0, "X", 1) == 1);
    BK_textarea_insert(u, 0, "z");
    CHECK(strcmp(BK_textarea_text(u), "zXabc") == 0);
    CHECK(BK_undo_depth(uc, &redo) == 0);
    CHECK(BK_undo(uc) == 0 && strcmp(BK_textarea_text(u), "zXabc") == 0);
    /* cancelling a burst while a redo tail exists leaves valid history */
    BKNode *vroot = BK_node_new("column");
    BKNode *v = BK_node_new("textarea");
    BK_node_add(vroot, v, -1);
    BKContext *vc = BK_context_new(vroot);
    BK_set_str(v, "value", "abc");
    BK_focus_node(vc, v);
    BK_textarea_set_caret(v, 3);
    BK_key(vc, "X", "X", 0);
    BK_key(vc, "", "Home", 0);
    BK_key(vc, "Y", "Y", 0);
    CHECK(strcmp(BK_textarea_text(v), "YabcX") == 0);
    CHECK(BK_undo(vc) == 1 && strcmp(BK_textarea_text(v), "abcX") == 0);
    BK_textarea_set_caret(v, 4);
    BK_key(vc, "", "BackSpace", 0); /* cancels the recorded X, with Y in the redo tail */
    CHECK(strcmp(BK_textarea_text(v), "abc") == 0);
    CHECK(BK_undo(vc) == 0 && strcmp(BK_textarea_text(v), "abc") == 0);
    BK_context_free(vc);
    BK_node_free(vroot);
    BK_context_free(uc);
    BK_node_free(uroot);
  }

  /* -- soft wrap: caret affinity at soft breaks and position on the owning row ---------- */
  {
    static const char *long_text =
      "aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk llll mmmm nnnn oooo pppp "
      "qqqq rrrr ssss tttt uuuu vvvv wwww xxxx yyyy zzzz "
      "aaaa bbbb cccc dddd eeee ffff gggg hhhh iiii jjjj kkkk llll mmmm nnnn oooo pppp "
      "qqqq rrrr ssss tttt uuuu vvvv wwww xxxx yyyy zzzz";
    BKNode *wroot = BK_node_new("column");
    BKNode *w = BK_node_new("textarea");
    BK_set_num(w, "rows", 6);
    BK_set_num(w, "wrap", 1);
    BK_set_str(w, "value", long_text);
    BK_node_add(wroot, w, -1);
    BKContext *wc = BK_context_new(wroot);
    BuiRaster *wr = BUI_raster_create(W, H);
    BK_render(wc, wr, W, H, 1);
    float wx0, wy0, wh, px, py, ph;
    BK_textarea_pos(w, 0, &wx0, &wy0, &wh);
    const int wlen = BK_textarea_length(w);
    int soft = -1;
    for (int i = 1; i <= wlen; i++) {
      BK_textarea_pos(w, i, &px, &py, &ph);
      if (py > wy0 + 0.5f) {
        soft = i;
        break;
      }
    }
    CHECK(soft > 0);
    /* the glyph at a soft break starts the continuation row, on the same left edge */
    BK_textarea_pos(w, soft, &px, &py, &ph);
    CHECK(py > wy0 + 0.5f && py < wy0 + wh * 1.5f);
    CHECK(px >= wx0 - 0.5f && px <= wx0 + 0.5f);
    /* Down from Home (want_x 0) moves onto the continuation row and keeps going */
    BK_focus_node(wc, w);
    BK_key(wc, "", "Home", 0);
    BK_key(wc, "", "Down", 0);
    CHECK(BK_textarea_caret(w) == soft);
    BK_textarea_pos(w, BK_textarea_caret(w), &px, &py, &ph);
    const float yrow1 = py;
    BK_key(wc, "", "Down", 0);
    CHECK(BK_textarea_caret(w) > soft);
    BK_textarea_pos(w, BK_textarea_caret(w), &px, &py, &ph);
    CHECK(py > yrow1 + 0.5f);
    /* Home from mid continuation row stays on that row's start, and Down advances */
    BK_textarea_set_caret(w, soft + 1);
    BK_key(wc, "", "Home", 0);
    CHECK(BK_textarea_caret(w) == soft);
    BK_key(wc, "", "Down", 0);
    CHECK(BK_textarea_caret(w) > soft);
    BK_textarea_pos(w, BK_textarea_caret(w), &px, &py, &ph);
    CHECK(py > yrow1 + 0.5f);
    BK_context_free(wc);
    BUI_raster_free(wr);
    BK_node_free(wroot);
  }

  BK_context_free(ctx);
  BUI_raster_free(raster);
  BK_node_free(root);
  return g_fail ? 1 : 0;
}