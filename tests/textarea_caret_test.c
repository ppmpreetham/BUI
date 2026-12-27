/* Textarea caret options: steady by default (Blender's look), blink opt-in with a settable
 * interval, and no timer wakeups while blink is off.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <math.h>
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

enum { W = 320, H = 220 };

static BKContext *g_ctx;
static BuiRaster *g_raster;
static int g_sched_calls, g_sched_ms, g_sched_timer;

static void host_schedule(void *data, int ms, int timer)
{
  (void)data;
  g_sched_calls++;
  g_sched_ms = ms;
  g_sched_timer = timer;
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

int main(void)
{
  BKNode *col = BK_node_new("column");
  BKNode *area = BK_node_new("textarea");
  BK_set_str(area, "value", "abc");
  BK_node_add(col, area, -1);
  g_ctx = BK_context_new(col);
  g_raster = BUI_raster_create(W, H);
  BKHost host = {0};
  host.schedule = host_schedule;
  BK_context_set_host(g_ctx, &host);
  draw();

  /* defaults: Blender's caret, steady and silent */
  CHECK(BK_textarea_caret_style(area) == 0);
  CHECK(BK_textarea_caret_blink(area) == 0);
  CHECK(fabs(BK_textarea_caret_blink_interval(area) - 0.53) < 1e-9);
  CHECK(BK_textarea_ime_enabled(area) == 1);

  /* focused with blink off: no blink timer is armed */
  g_sched_calls = 0;
  click(area, 95);
  draw();
  CHECK(g_sched_calls == 0);

  /* blink on: the next blink is armed with the default interval */
  BK_textarea_set_caret_blink(area, 1);
  CHECK(BK_textarea_caret_blink(area) == 1);
  g_sched_calls = 0;
  draw();
  CHECK(g_sched_calls == 1);
  CHECK(g_sched_timer == -1); /* BK_TIMER_CUSTOM */
  CHECK(g_sched_ms > 0 && g_sched_ms <= 600);

  /* a settable interval: fire the pending timer, then the new interval is used */
  BK_textarea_set_caret_blink_interval(area, 1.0);
  CHECK(fabs(BK_textarea_caret_blink_interval(area) - 1.0) < 1e-9);
  draw();
  g_sched_calls = 0;
  BK_timer(g_ctx, -1); /* the host's pending custom timer fires */
  CHECK(g_sched_calls == 1);
  CHECK(g_sched_timer == -1);
  CHECK(g_sched_ms > 900 && g_sched_ms <= 1000);

  /* an interval below the minimum is clamped, and changing settings resets the phase */
  BK_textarea_set_caret_blink_interval(area, 0.0);
  CHECK(BK_textarea_caret_blink_interval(area) >= 0.05);
  BK_textarea_set_caret_blink_interval(area, 0.25);
  BK_textarea_set_caret_blink_interval(area, INFINITY);
  CHECK(fabs(BK_textarea_caret_blink_interval(area) - 0.25) < 1e-9);
  BK_textarea_set_caret_blink_interval(area, NAN);
  CHECK(fabs(BK_textarea_caret_blink_interval(area) - 0.25) < 1e-9);
  BK_textarea_set_caret_blink_interval(area, 1e9);
  CHECK(BK_textarea_caret_blink_interval(area) <= 3600.0);
  BK_textarea_set_caret_blink_interval(area, 0.25);

  /* blink off again: the timer stops being re-armed */
  BK_textarea_set_caret_blink(area, 0);
  CHECK(BK_textarea_caret_blink(area) == 0);
  g_sched_calls = 0;
  draw();
  BK_timer(g_ctx, -1); /* a stale timer wake changes nothing and arms nothing */
  draw();
  CHECK(g_sched_calls == 0);

  /* block caret: style is an option on both looks, independent of blink */
  BK_textarea_set_caret_style(area, 1);
  CHECK(BK_textarea_caret_style(area) == 1);
  BK_textarea_set_caret_style(area, 0);
  CHECK(BK_textarea_caret_style(area) == 0);

  /* selection: Blender paints the caret during a selection, the browser hides it */
  BK_textarea_set_caret_blink(area, 1);
  BK_textarea_set_caret_blink_interval(area, 0.25);
  BK_set_str(area, "value", "ab");
  click(area, 50);
  BK_textarea_set_selection(area, 0, 2);
  g_sched_calls = 0;
  BK_timer(g_ctx, -1); /* Blender's field keeps blinking during a selection */
  CHECK(g_sched_calls == 1);
  BK_set_num(area, "html", 1);
  BK_textarea_set_selection(area, 0, 2);
  g_sched_calls = 0;
  BK_timer(g_ctx, -1); /* the browser hides the caret: no blink wakeups */
  CHECK(g_sched_calls == 0);
  BK_textarea_set_caret(area, 1);
  g_sched_calls = 0;
  BK_timer(g_ctx, -1);
  CHECK(g_sched_calls == 1);

  /* a caret scrolled out of the visible lines does not drive blink wakeups */
  BK_set_num(area, "html", 0);
  BK_set_num(area, "rows", 3);
  BK_set_str(area, "value", "l0\nl1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nl10\nl11");
  BK_textarea_set_caret_blink(area, 1);
  BK_textarea_set_caret_blink_interval(area, 0.25);
  click(area, 50);
  BK_textarea_set_caret(area, 0); /* caret on the first line */
  draw();
  int ar[4];
  BK_node_rect(area, ar);
  const int acx = ar[0] + ar[2] / 2, acy = ar[1] + ar[3] / 2;
  BK_wheel(g_ctx, acx, acy, -1, 0);
  BK_wheel(g_ctx, acx, acy, -1, 0);
  BK_wheel(g_ctx, acx, acy, -1, 0);
  BK_wheel(g_ctx, acx, acy, -1, 0);
  g_sched_calls = 0;
  draw();
  CHECK(g_sched_calls == 0); /* the caret line scrolled above the visible range */
  BK_wheel(g_ctx, acx, acy, 1, 0);
  BK_wheel(g_ctx, acx, acy, 1, 0);
  BK_wheel(g_ctx, acx, acy, 1, 0);
  BK_wheel(g_ctx, acx, acy, 1, 0);
  g_sched_calls = 0;
  draw();
  CHECK(g_sched_calls == 1); /* back in view: the blink timer is armed again */

  BUI_raster_free(g_raster);
  BK_context_free(g_ctx);
  BK_node_free(col);
  if (!g_fail) {
    printf("textarea caret ok\n");
  }
  return g_fail;
}
