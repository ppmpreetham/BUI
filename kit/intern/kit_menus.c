/* Menus (dropdown, context, menu bar, submenus, type-to-search), pie menus
 * and popover panels; popup placement.
 *
 * As in Blender: menus open on press and pick on release, hovering a
 * submenu item opens it, typing searches every item including submenus,
 * Up/Down/Return/Right/Left navigate; pies pick by direction. Backgrounds
 * use widget_menu_back (soft shadow + menu_back colors), rows use
 * widget_menu_itembut with widget_state_menu_item.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "BUI_blender_c.h"
#include "blender/bk_blender.h"
#include "kit_intern.h"

static void menu_text_path(float x, float baseline, float cy, const char *s, const uchar c[4]);

static int u(void)
{
  return bk_unit();
}

/* -------------------------------------------------------------------- */
/** \name Menu specs (deep copies with retained refs)
 * \{ */

bool bk_menuspec_is_sep(const BKMenuSpec *s)
{
  return !s->text || strcmp(s->text, "-") == 0;
}

BKMenuSpec *bk_menuspec_copy(const BKMenuSpec *items, int n)
{
  if (n <= 0) {
    return NULL;
  }
  BKMenuSpec *out = (BKMenuSpec *)calloc((size_t)n, sizeof(BKMenuSpec));
  for (int i = 0; i < n; i++) {
    out[i] = items[i];
    out[i].text = bk_strdup(items[i].text ? items[i].text : "-");
    out[i].shortcut = items[i].shortcut ? bk_strdup(items[i].shortcut) : NULL;
    out[i].sub = items[i].nsub ? bk_menuspec_copy(items[i].sub, items[i].nsub) : NULL;
    bk_retain(items[i].ref);
  }
  return out;
}

void bk_menuspec_free(BKMenuSpec *items, int n)
{
  if (!items) {
    return;
  }
  for (int i = 0; i < n; i++) {
    free((char *)items[i].text);
    free((char *)items[i].shortcut);
    bk_menuspec_free((BKMenuSpec *)items[i].sub, items[i].nsub);
    bk_release(items[i].ref);
  }
  free(items);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Placement
 * \{ */

#define PLACE_NONE (-100000)

static BKPopupPlace *popup_place_of(BKNode *p)
{
  return (BKPopupPlace *)p->ext; /* every popup's ext starts with BKPopupPlace */
}

extern const BKClass bk_cls_menu;

static void place_init(BKPopupPlace *pl)
{
  pl->at_x = pl->at_y = PLACE_NONE;
  pl->side_x = pl->side_y = pl->side_xl = PLACE_NONE;
}

static BKMenuSpec *menu_items(BKNode *n, int *r_count);
static void menu_popup_clip(BKNode *p, int *h);
static void menu_fit_height(BKNode *p, int y, int win_h, int *h);
static int menu_min_height(BKNode *p);
static int menu_place_min(BKNode *p, int h);
static int menu_content_height(BKNode *n);
static int menu_arrow_band(void);
static void menu_ensure_hot(BKNode *n);

typedef struct MenuData {
  BKPopupPlace place;
  BKMenuSpec *all;
  int nall;
  BKMenuSpec *filtered; /* search results (owned) */
  int nfiltered;
  char *title, *current;
  char query[128];
  int from_row; /* row of the parent menu that opened this submenu */
  int content_h; /* the full menu height, before the window clamped it */
  int viewport_h; /* the height arranged last, to notice a resize */
  bool fresh;    /* placed since the popup opened: start at the top row */
  bool scrollable; /* the menu is taller than the window: it scrolls */
  bool scrollbar; /* opt-in: a thin scrollbar instead of Blender's clip arrows */
  int arrow_hot;  /* the hovered clip arrow: 0 none, 1 top, 2 bottom */
  double scroll_next; /* next hover auto-scroll tick (bk_time), 0 none */
  bool sb_drag;    /* the thumb is held */
  bool sb_track_press; /* the track was pressed, not the thumb */
  bool sb_hot;     /* the pointer is over the scrollbar */
  bool arrow_press; /* the press started on a clip arrow: its release picks no row */
  int sb_grab;     /* pointer offset from the thumb's top while held */
  float wheel_frac; /* sub-pixel wheel distance kept between events */
} MenuData;

#define MENU(n) ((MenuData *)(n)->ext)

void bk_popup_place(BKNode *p, int win_w, int win_h)
{
  if (p->cls == &bk_cls_pie) {
    bk_arrange(p, 0, 0, win_w, win_h);
    return;
  }
  BKPopupPlace *pl = popup_place_of(p);
  int w, h;
  bk_natural(p, &w, &h);
  menu_popup_clip(p, &h);
  int x, y;
  const BKNode *o = p->parent;
  if (pl->side_x != PLACE_NONE) { /* submenu beside its row */
    x = (pl->side_x + w <= win_w) ? pl->side_x : BK_MAX(0, pl->side_xl - w);
    y = BK_MAX(0, BK_MIN(pl->side_y, win_h - h));
  }
  else if (pl->at_x != PLACE_NONE) { /* at a point (context menus) */
    x = BK_MAX(0, BK_MIN(pl->at_x, win_w - w));
    y = pl->at_y;
    if (y + h > win_h) {
      /* Flip above when the whole menu fits there; otherwise a scrollable menu
       * can keep its anchor and clip in place, which is better than jumping to
       * the top of the window. Only flip when there is no room below for even
       * one row. */
      const int below = win_h - y;
      const int need = (p->cls == &bk_cls_menu && !BK_HTML(p)) ? menu_place_min(p, h) : h;
      if (y >= h) {
        y -= h;
      } else if (below < need) {
        y = 0;
      }
    }
  }
  else { /* below the owner; flipped above when there is no room */
    w = BK_MAX(w, o ? o->w : 0);
    const int ox = o ? o->x : 0, oy = o ? o->y : 0, oh = o ? o->h : 0;
    y = oy + oh;
    if (y + h > win_h && oy - h >= 0) {
      y = oy - h;
    }
    x = BK_MAX(0, BK_MIN(ox, win_w - w));
  }
  /* A menu that fits in the window but not below its owner opens upward
   * instead of being clipped to a strip. */
  if (p->cls == &bk_cls_menu && !BK_HTML(p) && h <= win_h && y + h > win_h) {
    y = win_h - h;
  }
  /* A menu with room for less than one row cannot be used: slide it up until
   * one row, its padding, and its title fit. */
  if (p->cls == &bk_cls_menu && !BK_HTML(p)) {
    const int minh = menu_place_min(p, h);
    if (win_h - y < minh) {
      y = BK_MAX(0, win_h - minh);
    }
  }
  menu_fit_height(p, y, win_h, &h);
  const int old_x = p->x, old_y = p->y;
  bk_arrange(p, x, y, w, h);
  if (old_x != p->x || old_y != p->y) {
    BKContext *ctx = bk_ctx(p);
    if (ctx) {
      bk_close_popups_after(ctx, p); /* a child's side_y was anchored to the old position */
    }
  }
  if (p->cls == &bk_cls_menu && !BK_HTML(p)) {
    MenuData *m = MENU(p);
    const bool resized = m->viewport_h > 0 && m->viewport_h != h;
    m->viewport_h = h;
    if (resized) {
      menu_ensure_hot(p); /* the focused row may have fallen outside the new viewport */
    }
  }
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Menu
 * \{ */

static BKRect pie_item_rect_pub(BKNode *n, int i);

static int menu_max_scroll(const BKNode *n)
{
  return BK_MAX(0, MENU((BKNode *)n)->content_h - n->h);
}

static void menu_scroll_to(BKNode *n, int scroll)
{
  const int next = BK_CLAMP(scroll, 0, menu_max_scroll(n));
  if (next != n->scroll) {
    BKContext *ctx = bk_ctx(n);
    n->scroll = next;
    /* A child menu points at the row it came from; that row moved. */
    if (ctx) {
      bk_close_popups_after(ctx, n);
    }
    bk_invalidate(n);
  }
}

/* A menu taller than the window is clipped to the window. Like Blender it
 * shows scroll arrows at the clipped ends (UI_BLOCK_CLIPTOP / CLIPBOTTOM) and
 * scrolls while one is hovered; the wheel, the keyboard and the optional thin
 * scrollbar scroll it too. The browser-look popup keeps Chrome's own behaviour. */
static void menu_popup_clip(BKNode *p, int *h)
{
  if (p->cls != &bk_cls_menu || BK_HTML(p)) {
    return;
  }
  MenuData *m = MENU(p);
  /* The scroll range is the extent the rows are actually drawn at: `bk_natural`
   * may include a font scale the row geometry does not. */
  *h = m->content_h = menu_content_height(p);
  if (!m->fresh) {
    p->scroll = 0;
    m->wheel_frac = 0.0f;
    m->arrow_hot = 0;
    m->scroll_next = 0.0;
    m->sb_drag = false;
    m->sb_track_press = false;
    m->sb_hot = false;
    m->arrow_press = false;
    m->fresh = true;
  }
}

static void menu_fit_height(BKNode *p, int y, int win_h, int *h)
{
  if (p->cls != &bk_cls_menu || BK_HTML(p)) {
    return;
  }
  MenuData *m = MENU(p);
  const int edge = win_h - y;
  if (edge < 1) {
    m->scrollable = false;
    if (p->scroll > 0) {
      p->scroll = 0;
      BKContext *ctx = bk_ctx(p);
      if (ctx) {
        bk_close_popups_after(ctx, p); /* a child pointed at a row that moved */
      }
      bk_invalidate(p);
    }
    return;
  }
  const int reserve = BK_MAX(24, (int) (1.2f * u()));
  if (*h <= edge) {
    m->scrollable = false; /* it fits: the bottom reserve is not taken */
  }
  else {
    /* It overflows: keep a gap at the window edge, but always at least one
     * row plus its padding and title. */
    const int avail = edge - reserve;
    m->scrollable = true;
    *h = BK_MIN(edge, BK_MAX(menu_min_height(p), avail));
  }
  const int max = BK_MAX(0, m->content_h - *h);
  if (p->scroll > max) {
    p->scroll = max;
    BKContext *ctx = bk_ctx(p);
    if (ctx) {
      bk_close_popups_after(ctx, p); /* the parent's rows shifted under its child */
    }
    bk_invalidate(p);
  }
}

static BKMenuSpec *menu_items(BKNode *n, int *r_count)
{
  MenuData *m = MENU(n);
  if (m->query[0]) {
    *r_count = m->nfiltered;
    return m->filtered;
  }
  *r_count = m->nall;
  return m->all;
}

static int menu_pad_blender(void)
{
  return bk_iround(0.2f * u()); /* UI_MENU_PADDING */
}
/* Browser look (a <select>'s popup, Chrome on Windows): a 1px border around
 * 17px option rows (13.33px text, padding 0 2px 1px, min-height 1.2em). */
static int menu_pad_n(const BKNode *n)
{
  return BK_HTML(n) ? BK_MAX(1, (int)floorf(bk_hpx(1.0f))) : menu_pad_blender();
}
#define menu_pad() menu_pad_n(n)
static int menu_row_h(const BKNode *n)
{
  return BK_HTML(n) ? bk_iround(bk_hpx(17.0f)) : u();
}
static int menu_sep_h_n(const BKNode *n)
{
  return BK_HTML(n) ? bk_iround(bk_hpx(9.0f)) : bk_iround(0.5f * u());
}
#define menu_sep_h() menu_sep_h_n(n)
static int menu_title_h(BKNode *n)
{
  return (MENU(n)->title || MENU(n)->query[0]) ? u() : 0;
}

/* The height the menu draws: padding, title, then every row or separator. This
 * is also the extent the scrollbar travels over. */
static int menu_content_height(BKNode *n)
{
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  int h = 2 * menu_pad_blender() + menu_title_h(n);
  for (int i = 0; i < count; i++) {
    h += bk_menuspec_is_sep(&items[i]) ? menu_sep_h_n(n) : menu_row_h(n);
  }
  if (count == 0 && MENU(n)->query[0]) {
    h += menu_row_h(n); /* "No results found" */
  }
  return h;
}

/* At least one complete row at any scroll alignment between both arrows, with
 * its padding and title. A scrolled menu shows an arrow band at each clipped
 * end; reserving 2 * row - 1 px of viewport means no offset can leave only
 * partial rows between the bands. */
static int menu_min_height(BKNode *n)
{
  return 2 * menu_pad_blender() + menu_title_h(n) + 2 * menu_arrow_band() +
         2 * menu_row_h(n) - 1;
}

/* Placement only needs the reserve for menus that actually clip; a menu whose
 * natural height is smaller fits at its requested anchor and stays there. */
static int menu_place_min(BKNode *p, int h)
{
  return BK_MIN(menu_min_height(p), h);
}

/* Blender clips a menu taller than the window and draws a scroll arrow at each
 * clipped end; hovering the arrow band scrolls it one row (UI_UNIT_Y) every
 * MENU_SCROLL_INTERVAL. The thin scrollbar is the option ("scrollbar" on the
 * menu node), for the VS Code menu shape. */
#define MENU_SCROLL_INTERVAL_S 0.1

static bool menu_scroll_arrows(const BKNode *n)
{
  const MenuData *m = MENU((BKNode *)n);
  return !BK_HTML(n) && m->scrollable && !m->scrollbar && menu_max_scroll(n) > 0;
}

/* UI_MENU_SCROLL_MOUSE: 14 px at scale 1. */
static int menu_arrow_band(void)
{
  return BK_MAX(1, bk_iround(0.7f * (float)u()));
}

/* Which clip arrows the scrolled view shows: the top one once rows above are
 * hidden, the bottom one while rows below remain. */
static void menu_clip_flags(const BKNode *n, bool *r_top, bool *r_bottom)
{
  bool top = false, bottom = false;
  if (menu_scroll_arrows(n)) {
    const int max = menu_max_scroll(n);
    top = n->scroll > 0;
    bottom = n->scroll < max;
  }
  *r_top = top;
  *r_bottom = bottom;
}

/* The rows' visible band: below the title, above the bottom padding, and
 * under the arrow bands of the clipped ends. */
static void menu_viewport(const BKNode *n, int *r_top, int *r_bot)
{
  const int p = menu_pad_n(n);
  int top = n->y + p + menu_title_h((BKNode *)n);
  int bot = n->y + n->h - p;
  bool at_top, at_bottom;
  menu_clip_flags(n, &at_top, &at_bottom);
  const int band = menu_arrow_band();
  if (at_top) {
    top += band;
  }
  if (at_bottom) {
    bot -= band;
  }
  *r_top = top;
  *r_bot = bot;
}

/* 1: the top arrow, 2: the bottom arrow, 0: elsewhere. Blender tests the block
 * rect up to UI_MENU_SCROLL_MOUSE from the clipped edge. */
static int menu_arrow_at(const BKNode *n, int x, int y)
{
  if (!menu_scroll_arrows(n) || !bk_contains((BKNode *)n, x, y)) {
    return 0;
  }
  bool at_top, at_bottom;
  menu_clip_flags(n, &at_top, &at_bottom);
  const int band = menu_arrow_band();
  const int top = n->y + menu_pad_n(n) + menu_title_h((BKNode *)n);
  const int bot = n->y + n->h - menu_pad_n(n);
  if (at_top && y >= n->y && y < top + band) {
    return 1;
  }
  if (at_bottom && y >= bot - band && y < n->y + n->h) {
    return 2;
  }
  return 0;
}

double bk_menu_scroll_due(const BKContext *ctx)
{
  double due = 0.0;
  for (int i = 0; i < ctx->npopups; i++) {
    const BKNode *p = ctx->popups[i];
    if (p->cls != &bk_cls_menu || BK_HTML(p) || !p->ext) {
      continue;
    }
    const MenuData *m = MENU((BKNode *)p);
    if (m->scroll_next > 0.0 && (due == 0.0 || m->scroll_next < due)) {
      due = m->scroll_next;
    }
  }
  return due;
}

bool bk_menu_scroll_tick(BKContext *ctx)
{
  const double now = bk_time() + 0.002;
  BKNode *target = NULL;
  int arrow = 0;
  for (int i = 0; i < ctx->npopups; i++) {
    BKNode *p = ctx->popups[i];
    if (p->cls != &bk_cls_menu || BK_HTML(p) || !p->ext) {
      continue;
    }
    MenuData *m = MENU(p);
    if (m->scroll_next <= 0.0 || m->scroll_next > now) {
      continue;
    }
    m->scroll_next = 0.0;
    if (m->arrow_hot == 0 || !menu_scroll_arrows(p) ||
        menu_arrow_at(p, ctx->pointer_x, ctx->pointer_y) != m->arrow_hot)
    {
      m->arrow_hot = 0; /* the pointer left the arrow without a move reaching it */
      continue;
    }
    if (target) {
      MENU(target)->arrow_hot = 0; /* only the topmost menu owns the pointer */
    }
    target = p;
    arrow = m->arrow_hot;
  }
  if (!target) {
    return false;
  }
  MenuData *m = MENU(target);
  const int dir = arrow == 1 ? -1 : 1;
  const int before = target->scroll;
  const int max = menu_max_scroll(target);
  if ((dir < 0 && before <= 0) || (dir > 0 && before >= max)) {
    m->arrow_hot = 0;
    return false;
  }
  menu_scroll_to(target, before + dir * menu_row_h(target));
  if (target->scroll == before) {
    m->arrow_hot = 0;
    return false;
  }
  m->scroll_next = bk_time() + MENU_SCROLL_INTERVAL_S;
  bk_invalidate(target);
  return true;
}

/* VS Code's thin scrollbar, opt-in: it sits inside the menu's right padding,
 * the track is the list's full height and the thumb is proportional to what is
 * visible. The default look is Blender's clip arrows above. */
static int menu_sb_w(const BKNode *n)
{
  const MenuData *m = MENU((BKNode *)n);
  return (m->scrollable && m->scrollbar) ? BK_MAX(4, bk_iround(0.35f * u())) : 0;
}

static int menu_sb_x(const BKNode *n)
{
  return n->x + n->w - menu_pad_n(n) - menu_sb_w(n);
}

static void menu_sb_geom(const BKNode *n, int *r_top, int *r_track, int *r_thumb_y,
                         int *r_thumb_h)
{
  const int top = n->y + menu_pad_n(n) + menu_title_h((BKNode *)n);
  const int track = BK_MAX(1, n->y + n->h - menu_pad_n(n) - top);
  const int max = menu_max_scroll(n);
  int thumb = max > 0 ? (int)((float)track * track / (track + max)) : track;
  const int cap = max > 0 ? BK_MAX(1, track - 1) : track;
  thumb = BK_MIN(cap, BK_MAX(BK_MAX(16, menu_row_h(n)), thumb));
  *r_top = top;
  *r_track = track;
  *r_thumb_y = top + (max > 0 ? (int)((float)(track - thumb) * n->scroll / max) : 0);
  *r_thumb_h = thumb;
}

/* 1: the thumb, 2: the track above it, 3: the track below it, 0: elsewhere. */
static int menu_sb_hit(const BKNode *n, int x, int y)
{
  const MenuData *m = MENU((BKNode *)n);
  if (!m->scrollable || !m->scrollbar) {
    return 0;
  }
  const int sbx = menu_sb_x(n), sbw = menu_sb_w(n);
  if (x < sbx || x >= sbx + sbw) {
    return 0;
  }
  int top, track, ty, th;
  menu_sb_geom(n, &top, &track, &ty, &th);
  if (y < top || y >= top + track) {
    return 0;
  }
  if (y >= ty && y < ty + th) {
    return 1;
  }
  return y < ty ? 2 : 3;
}

static void menu_sb_drag_to(BKNode *n, int y)
{
  int top, track, ty, th;
  menu_sb_geom(n, &top, &track, &ty, &th);
  const int max = menu_max_scroll(n);
  if (max <= 0 || track <= th) {
    return;
  }
  const int target = y - MENU(n)->sb_grab;
  const int next = (int)((float)(target - top) * max / (track - th) + 0.5f);
  menu_scroll_to(n, next);
}

static void menu_row_geom(BKNode *n, int row, int *r_y, int *r_h)
{
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  int y = menu_pad() + menu_title_h(n) - n->scroll;
  for (int i = 0; i < count; i++) {
    const int h = bk_menuspec_is_sep(&items[i]) ? menu_sep_h() : menu_row_h(n);
    if (i == row) {
      *r_y = n->y + y;
      *r_h = h;
      return;
    }
    y += h;
  }
  *r_y = n->y + y;
  *r_h = 0;
}

static int menu_row_at(BKNode *n, int y)
{
  int top, bottom;
  menu_viewport(n, &top, &bottom);
  if (y < top || y >= bottom) {
    return -1;
  }
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  for (int i = 0; i < count; i++) {
    int ry, rh;
    menu_row_geom(n, i, &ry, &rh);
    if (y >= ry && y < ry + rh) {
      return (!bk_menuspec_is_sep(&items[i]) && items[i].enabled) ? i : -1;
    }
  }
  return -1;
}

static bool menu_has_icons(BKMenuSpec *items, int count)
{
  for (int i = 0; i < count; i++) {
    if (!bk_menuspec_is_sep(&items[i]) && (items[i].icon || items[i].checked >= 0)) {
      return true;
    }
  }
  return false;
}

/* Keep the row the keyboard landed on visible. */
static void menu_ensure_hot(BKNode *n)
{
  if (n->hot < 0) {
    return;
  }
  int top, bottom;
  menu_viewport(n, &top, &bottom);
  int ry, rh;
  menu_row_geom(n, n->hot, &ry, &rh);
  if (ry < top) {
    menu_scroll_to(n, n->scroll - (top - ry));
  }
  else if (ry + rh > bottom) {
    menu_scroll_to(n, n->scroll + (ry + rh - bottom));
  }
}

/* -- browser look: a <select> popup -- */

#define HTML_GROUP_LABEL (-2) /* BKMenuSpec.checked of an <optgroup> label row */

static float html_menu_font_begin(void)
{
  const float saved = bk_text_scale;
  bk_text_scale = BK_HTML_SCALE();
  bk_html_text_scale = bk_text_scale;
  return saved;
}

/* option text start: padding-inline 2px + 2px (Chrome's popup), +16px under an <optgroup> */
static float html_menu_text_x(const BKMenuSpec *items, int i)
{
  if (items[i].checked == HTML_GROUP_LABEL) {
    return bk_hpx(4.0f);
  }
  for (int k = i - 1; k >= 0; k--) {
    if (items[k].checked == HTML_GROUP_LABEL) {
      return bk_hpx(20.0f);
    }
  }
  return bk_hpx(4.0f);
}

static void html_menu_measure(BKNode *n, int *rw, int *rh)
{
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  const float saved = html_menu_font_begin();
  float w = 0;
  int h = 0;
  for (int i = 0; i < count; i++) {
    if (bk_menuspec_is_sep(&items[i])) {
      h += menu_sep_h();
      continue;
    }
    h += menu_row_h(n);
    w = BK_MAX(w, html_menu_text_x(items, i) +
                      bk_text_width(items[i].text, -1, items[i].checked == HTML_GROUP_LABEL) +
                      bk_hpx(4.0f));
  }
  bk_text_scale = saved;
  *rw = (int)ceilf(w) + 2 * menu_pad();
  *rh = BK_MAX(h, menu_row_h(n)) + 2 * menu_pad();
}

static void html_menu_draw(BKNode *n)
{
  const float saved = html_menu_font_begin();
  float c[4];
  bk_argb(0xFFFFFFFFu, c);
  float b[4];
  bk_argb(0xFF767676u, b);
  bk_html_box(n->x, n->y, n->w, n->h, 0.0f, c, b, (float)menu_pad());
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  const int p = menu_pad();
  bk_clip_push(n->x + p, n->y + p, n->w - 2 * p, n->h - 2 * p);
  for (int i = 0; i < count; i++) {
    int ry, rh;
    menu_row_geom(n, i, &ry, &rh);
    const BKMenuSpec *it = &items[i];
    const BKRect row = bk_rect(n->x + p, ry, n->w - 2 * p, rh);
    if (bk_menuspec_is_sep(it)) { /* <hr> in a select */
      bk_argb(0xFFC0C0C0u, c);
      bk_fill_f(row.xmin + bk_hpx(4.0f), ry + rh / 2, bk_rw(&row) - bk_hpx(8.0f),
                BK_MAX(1.0f, floorf(bk_hpx(1.0f))), c);
      continue;
    }
    const bool group = it->checked == HTML_GROUP_LABEL;
    const bool hot = i == n->hot && it->enabled && !group;
    static const uchar black[4] = {0, 0, 0, 255}, white[4] = {255, 255, 255, 255},
                       gray[4] = {16, 16, 16, 77};
    if (hot) { /* the highlighted option: Highlight / HighlightText */
      bk_argb(0xFF1E90FFu, c);
      bk_fill_f(row.xmin, row.ymin, bk_rw(&row), rh, c);
    }
    const uchar *tc = hot ? white : ((it->enabled || group) ? black : gray);
    bk_text(row.xmin + html_menu_text_x(items, i), bk_text_baseline(&row), it->text, -1, tc,
            group);
  }
  bk_clip_pop();
  bk_text_scale = saved;
}

/* Typeahead: a printable key moves to the next option starting with it. */
static int html_menu_typeahead(BKNode *n, BKEvent *e)
{
  if (!e->text || (unsigned char)e->text[0] < 0x20 || EV_CTRL(e)) {
    return 0;
  }
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  const int ch = tolower((unsigned char)e->text[0]);
  for (int k = 1; k <= count; k++) {
    const int i = ((n->hot < 0 ? -1 : n->hot) + k + count) % count;
    const BKMenuSpec *it = &items[i];
    if (!bk_menuspec_is_sep(it) && it->enabled && tolower((unsigned char)it->text[0]) == ch) {
      n->hot = i;
      bk_invalidate(n);
      break;
    }
  }
  return 1;
}

static void menu_measure(BKNode *n, int *rw, int *rh)
{
  if (BK_HTML(n)) {
    html_menu_measure(n, rw, rh);
    return;
  }
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  const float uu = (float)u();
  float text_w = 0, sc_w = 0;
  bool sub = false;
  int h = 0;
  for (int i = 0; i < count; i++) {
    if (bk_menuspec_is_sep(&items[i])) {
      h += menu_sep_h();
      continue;
    }
    h += u();
    text_w = BK_MAX(text_w, bk_text_width(items[i].text, -1, false));
    if (items[i].shortcut) {
      sc_w = BK_MAX(sc_w, bk_text_width(items[i].shortcut, -1, false));
    }
    sub |= items[i].nsub > 0;
  }
  float w = text_w + 2 * bk_pad() + (menu_has_icons(items, count) ? bk_icon_size() + 0.3f * uu : 0);
  w += sc_w > 0 ? sc_w + 1.5f * uu : 0;
  w += sub ? uu : 0;
  if (MENU(n)->title) {
    w = BK_MAX(w, bk_text_width(MENU(n)->title, -1, false) + 2 * bk_pad());
  }
  w = BK_MAX(w, 9 * uu); /* UI_MENU_WIDTH_MIN */
  if (count == 0 && MENU(n)->query[0]) {
    h = u(); /* "No results found" */
  }
  *rw = (int)w + 2 * menu_pad();
  *rh = BK_MAX(h, u()) + menu_title_h(n) + 2 * menu_pad();
}

static int menu_child_row(BKNode *n)
{
  BKContext *ctx = bk_ctx(n);
  const int k = ctx ? bk_popup_index(ctx, n) : -1;
  if (k >= 0 && k + 1 < ctx->npopups && ctx->popups[k + 1]->parent == n) {
    return MENU(ctx->popups[k + 1])->from_row;
  }
  return -1;
}

static void menu_open_sub(BKNode *n, int row)
{
  BKContext *ctx = bk_ctx(n);
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  if (!ctx || row < 0 || row >= count || !items[row].nsub || menu_child_row(n) == row) {
    return;
  }
  BKNode *sub = bk_menu_new(items[row].sub, items[row].nsub, NULL, NULL);
  int ry, rh;
  menu_row_geom(n, row, &ry, &rh);
  MENU(sub)->place.side_x = n->x + n->w;
  MENU(sub)->place.side_y = ry - menu_pad();
  MENU(sub)->place.side_xl = n->x;
  MENU(sub)->from_row = row;
  bk_open_popup(ctx, sub, n, n);
}

static BKNode *menu_root(BKNode *n)
{
  while (n->parent && n->parent->cls == &bk_cls_menu) {
    n = n->parent;
  }
  return n;
}

static void menu_pick(BKNode *n, int row)
{
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  if (row < 0 || row >= count || bk_menuspec_is_sep(&items[row]) || !items[row].enabled) {
    return;
  }
  if (items[row].nsub) {
    menu_open_sub(n, row);
    return;
  }
  BKContext *ctx = bk_ctx(n);
  if (!ctx) {
    return;
  }
  /* take what we need before the menus (and their copies) are freed */
  void (*fn)(void *) = items[row].fn;
  void *data = items[row].data;
  void *ref = items[row].ref;
  BKNode *owner = menu_root(n)->parent;
  if (MENU(menu_root(n))->query[0]) {
    /* a menu-search result: remembered as a recent search (interface_string_search.cc) */
    bk_search_recent_add(items[row].text);
  }
  bk_retain(ref);
  BK_close_popups(ctx);
  if (fn) {
    fn(data);
  }
  else if (ref) {
    if (ctx->host.emit) {
      ctx->host.emit(ctx->host.data, owner, BK_EV_CALL, ref, 0, 0);
    }
  }
  else if (owner && owner->cls->popup_pick) {
    owner->cls->popup_pick(owner, data);
  }
  else if (owner && (owner->cls == &bk_cls_dropdown || owner->cls == &bk_cls_enum)) {
    bk_set_value(owner, (double)(intptr_t)data); /* enum menu: the item index */
  }
  bk_release(ref);
}

static void menu_filter_walk(MenuData *m, const BKMenuSpec *items, int count, const char *path,
                             const char *q, BKMenuSpec **out, int *nout, int *cap)
{
  for (int i = 0; i < count; i++) {
    const BKMenuSpec *it = &items[i];
    if (bk_menuspec_is_sep(it)) {
      continue;
    }
    char full[512];
    if (path[0]) {
      snprintf(full, sizeof(full), "%s \xe2\x96\xb8 %s", path, it->text);
    }
    else {
      snprintf(full, sizeof(full), "%s", it->text);
    }
    if (it->nsub) {
      menu_filter_walk(m, it->sub, it->nsub, full, q, out, nout, cap);
      continue;
    }
    /* every leaf is a candidate; Blender's string search filters and ranks them */
    if (*nout == *cap) {
      *cap = *cap ? *cap * 2 : 16;
      *out = (BKMenuSpec *)realloc(*out, sizeof(BKMenuSpec) * (size_t)*cap);
    }
    BKMenuSpec s = *it;
    s.text = bk_strdup(full);
    s.shortcut = it->shortcut ? bk_strdup(it->shortcut) : NULL;
    s.sub = NULL;
    s.nsub = 0;
    bk_retain(s.ref);
    (*out)[(*nout)++] = s;
  }
}

static void menu_filter(BKNode *n)
{
  MenuData *m = MENU(n);
  bk_menuspec_free(m->filtered, m->nfiltered);
  m->filtered = NULL;
  m->nfiltered = 0;
  if (m->query[0]) {
    /* Blender's menu search (interface_template_search_menu.cc): every leaf as
     * "Menu ▸ Submenu ▸ Item", filtered and ranked by blenlib's
     * string_search (word-initial matches, typo tolerance, recent items first),
     * weighting the last group (the item itself). */
    BKMenuSpec *all = NULL;
    int nall = 0, cap = 0;
    menu_filter_walk(m, m->all, m->nall, "", m->query, &all, &nall, &cap);
    BUIStringSearch *search = BUI_string_search_new(bk_search_recent_cache(),
                                                    BUI_SEARCH_MAIN_LAST);
    for (int i = 0; i < nall; i++) {
      BUI_string_search_add(search, all[i].text, (void *)(intptr_t)(i + 1), 0);
    }
    void **found = (void **)malloc(sizeof(void *) * (size_t)(nall ? nall : 1));
    const int nfound = BUI_string_search_query(search, m->query, found, nall);
    BUI_string_search_free(search);
    bool *used = (bool *)calloc((size_t)(nall ? nall : 1), sizeof(bool));
    m->filtered = nfound ? (BKMenuSpec *)malloc(sizeof(BKMenuSpec) * (size_t)nfound) : NULL;
    for (int k = 0; k < nfound && k < nall; k++) {
      const int i = (int)(intptr_t)found[k] - 1;
      m->filtered[m->nfiltered++] = all[i];
      used[i] = true;
    }
    for (int i = 0; i < nall; i++) {
      if (!used[i]) {
        free((char *)all[i].text);
        free((char *)all[i].shortcut);
        bk_release(all[i].ref);
      }
    }
    free(used);
    free(found);
    free(all);
  }
  n->hot = (m->query[0] && m->nfiltered) ? 0 : -1;
  n->scroll = 0; /* a new filter starts at its first row */
  bk_relayout(n); /* before the placing: it reads the natural size */
  BKContext *ctx = bk_ctx(n);
  if (ctx) {
    bk_close_popups_after(ctx, n);
    bk_invalidate(n); /* old size */
    bk_popup_place(n, ctx->win_w, ctx->win_h);
  }
  bk_invalidate(n);
}

/* Point the hover auto-scroll at the clip arrow under (x, y), if any. */
static void menu_arrow_hover(BKNode *n, int x, int y)
{
  MenuData *m = MENU(n);
  const int arrow = menu_arrow_at(n, x, y);
  if (arrow == 0) {
    m->arrow_hot = 0;
    m->scroll_next = 0.0;
    return;
  }
  if (m->arrow_hot == arrow && m->scroll_next > 0.0) {
    return;
  }
  m->arrow_hot = arrow;
  m->scroll_next = bk_time() + MENU_SCROLL_INTERVAL_S;
  BKContext *ctx = bk_ctx(n);
  if (ctx) {
    bk_ctx_arm_timer(ctx);
  }
}

static int menu_leave(BKNode *n)
{
  MenuData *m = MENU(n);
  if (!m) {
    return 0;
  }
  const bool active = m->arrow_hot != 0 || m->scroll_next > 0.0;
  m->arrow_hot = 0;
  m->scroll_next = 0.0;
  return active ? 1 : 0;
}

static int menu_move(BKNode *n, BKEvent *e)
{
  MenuData *m = MENU(n);
  if (m->sb_drag) {
    menu_sb_drag_to(n, e->y);
    return 1;
  }
  const int sbx = menu_sb_x(n), sbw = menu_sb_w(n);
  const bool on_sb = sbw > 0 && e->x >= sbx && e->x < sbx + sbw;
  if (on_sb != m->sb_hot) {
    m->sb_hot = on_sb;
    bk_invalidate(n);
  }
  menu_arrow_hover(n, e->x, e->y);
  const int hot = on_sb ? -1 : menu_row_at(n, e->y);
  if (BK_HTML(n) && (hot < 0 || !bk_contains(n, e->x, e->y))) {
    return 0; /* the highlight stays on the last option (Chrome) */
  }
  if (hot == n->hot) {
    return 0;
  }
  n->hot = hot;
  bk_invalidate(n);
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  if (hot >= 0 && items[hot].nsub) {
    menu_open_sub(n, hot);
  }
  else if (hot >= 0 && menu_child_row(n) >= 0) {
    bk_close_popups_after(bk_ctx(n), n);
  }
  return 1;
}

static int menu_drag(BKNode *n, BKEvent *e)
{
  if (MENU(n)->sb_drag) {
    menu_sb_drag_to(n, e->y);
    return 1;
  }
  return 0;
}

static int menu_press(BKNode *n, BKEvent *e)
{
  MenuData *m = MENU(n);
  const int sb = menu_sb_hit(n, e->x, e->y);
  m->sb_track_press = false;
  if (sb == 1) {
    int top, track, ty, th;
    menu_sb_geom(n, &top, &track, &ty, &th);
    m->sb_drag = true;
    m->sb_grab = e->y - ty;
    return 1;
  }
  if (sb >= 2) {
    m->sb_track_press = true;
    const int top = n->y + menu_pad() + menu_title_h(n);
    const int bottom = n->y + n->h - menu_pad();
    const int page = BK_MAX(menu_row_h(n), (bottom - top) - menu_row_h(n));
    menu_scroll_to(n, n->scroll + (sb == 2 ? -page : page));
    return 1;
  }
  m->arrow_press = menu_arrow_at(n, e->x, e->y) != 0; /* an arrow press only scrolls */
  menu_arrow_hover(n, e->x, e->y); /* a press on an arrow band is no row */
  return 1;
}

static int menu_release(BKNode *n, BKEvent *e)
{
  MenuData *m = MENU(n);
  if (m->sb_drag) {
    m->sb_drag = false;
    return 1; /* the thumb was dragged, not a row picked */
  }
  if (m->sb_track_press) {
    m->sb_track_press = false;
    return 1; /* the press began on the track, wherever it ended */
  }
  if (m->arrow_press) {
    m->arrow_press = false;
    return 1; /* the press began on a clip arrow, even if scrolling hid it */
  }
  if (menu_sb_hit(n, e->x, e->y)) {
    return 1; /* a scrollbar click, not a row */
  }
  const int row = menu_row_at(n, e->y);
  if (bk_contains(n, e->x, e->y) && row >= 0) {
    menu_pick(n, row);
  }
  return 1;
}

static int g_menu_wheel_rows = 1; /* BK_set_menu_wheel_rows: one row (UI_UNIT_Y) per notch */

void BK_set_menu_wheel_rows(int rows)
{
  g_menu_wheel_rows = rows < 1 ? 1 : rows;
}

int BK_menu_wheel_rows(void)
{
  return g_menu_wheel_rows;
}

static int menu_wheel(BKNode *n, BKEvent *e)
{
  const int max = menu_max_scroll(n);
  if (max <= 0) {
    return 0;
  }
  MenuData *m = MENU(n);
  if (e->mods & (BK_SHIFT | BK_CTRL | BK_ALT)) {
    return 0; /* Blender leaves the wheel alone while a modifier is held */
  }
  if (e->wheel_x != 0.0f) {
    return 0; /* sideways motion: the menu only scrolls vertically */
  }
  /* A notch walks whole rows: one (UI_UNIT_Y) by default, as Blender's
   * scrolling does. A precise wheel or touchpad distance is already in pixels
   * and moves exactly as far as it says. */
  float step = e->wheel_y != 0.0f
    ? e->wheel_y
    : e->delta * (float)g_menu_wheel_rows * menu_row_h(n);
  /* Moving further than the strip can scroll does not show more of it: clamp
   * the step before it joins the accumulator, so an extreme value (a huge
   * BK_set_menu_wheel_rows, a huge pixel delta) cannot overflow the int cast
   * below. Small fractional distances still accumulate as before. */
  const float limit = (float) max + (float) menu_row_h(n);
  if (step > limit) {
    step = limit;
  }
  else if (step < -limit) {
    step = -limit;
  }
  m->wheel_frac += step;
  const int whole = (int) m->wheel_frac;
  if (whole != 0) {
    m->wheel_frac -= whole;
    menu_scroll_to(n, n->scroll - whole);
  }
  return 1;
}

static void menu_step(BKNode *n, int d)
{
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  int i = n->hot;
  for (int k = 0; k < count; k++) {
    i = i >= 0 ? (i + d + count) % count : (d > 0 ? 0 : count - 1);
    if (!bk_menuspec_is_sep(&items[i]) && items[i].enabled) {
      n->hot = i;
      menu_ensure_hot(n);
      bk_invalidate(n);
      return;
    }
  }
}

static int menu_search_key(BKNode *n, BKEvent *e)
{
  MenuData *m = MENU(n);
  if (bk_keysym_is(e->keysym, "Escape") && m->query[0]) {
    m->query[0] = 0;
    menu_filter(n);
    return 1;
  }
  if (bk_keysym_is(e->keysym, "BackSpace") && m->query[0]) {
    size_t l = strlen(m->query);
    do {
      l--;
    } while (l > 0 && ((unsigned char)m->query[l] & 0xC0) == 0x80);
    m->query[l] = 0;
    menu_filter(n);
    return 1;
  }
  if (e->text && (unsigned char)e->text[0] >= 0x20 && !EV_CTRL(e) &&
      strlen(m->query) + strlen(e->text) < sizeof(m->query) - 1)
  {
    strcat(m->query, e->text);
    menu_filter(n);
    return 1;
  }
  return 0;
}

static int menu_key(BKNode *n, BKEvent *e)
{
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  if (bk_keysym_is(e->keysym, "Down") || bk_keysym_is(e->keysym, "Up")) {
    menu_step(n, bk_keysym_is(e->keysym, "Down") ? 1 : -1);
    return 1;
  }
  if (bk_keysym_is(e->keysym, "Return") || bk_keysym_is(e->keysym, "KP_Enter")) {
    menu_pick(n, n->hot);
    return 1;
  }
  if (bk_keysym_is(e->keysym, "Right") && n->hot >= 0 && n->hot < count && items[n->hot].nsub) {
    menu_open_sub(n, n->hot);
    return 1;
  }
  if (bk_keysym_is(e->keysym, "Left") && n->parent && n->parent->cls == &bk_cls_menu) {
    bk_close_popups_after(bk_ctx(n), n->parent);
    return 1;
  }
  if (BK_HTML(n)) {
    if (bk_keysym_is(e->keysym, "Home") || bk_keysym_is(e->keysym, "End")) {
      n->hot = -1;
      menu_step(n, bk_keysym_is(e->keysym, "Home") ? 1 : -1);
      return 1;
    }
    if (bk_keysym_is(e->keysym, "space") || bk_keysym_is(e->keysym, "Tab")) {
      menu_pick(n, n->hot); /* Chrome: Space / Tab accept the highlighted option */
      return 1;
    }
    return html_menu_typeahead(n, e);
  }
  /* typing always searches from the top menu (Blender menu search) */
  return menu_search_key(menu_root(n), e);
}

static void menu_check_icon(float cx, float cy, bool on)
{
  const int s = bk_iround(0.6f * u());
  BKRect r = bk_rect((int)(cx - s * 0.5f), (int)(cy - s * 0.5f), s, s);
  BKWCol w;
  bk_widget_state(&w, &bk_theme.option, on ? ST_SELECT : 0);
  bk_widget_optionbut(&w, &r, on ? ST_SELECT : 0);
}

static void menu_draw(BKNode *n)
{
  if (BK_HTML(n)) {
    html_menu_draw(n);
    return;
  }
  MenuData *m = MENU(n);
  BKRect r = bk_node_rect(n);
  bk_widget_menu_back(&r, CNR_ALL);
  const int p = menu_pad(), th = menu_title_h(n);
  const float uu = (float)u();
  const BKWCol *mi = &bk_theme.menu_item;
  if (m->query[0]) {
    uchar ic[4];
    memcpy(ic, mi->text, 4);
    ic[3] = 180;
    bk_icon(bk_icons_lookup("SEARCH"), n->x + p + 0.2f * uu + bk_icon_size() * 0.5f,
            n->y + p + th * 0.5f, ic, 1.0f, 0);
    BKRect qr = bk_rect(n->x + p + bk_icon_size() + (int)(0.3f * uu) - bk_pad(), n->y + p,
                        n->w - 2 * p, th);
    bk_text_in(&qr, m->query, mi->text, BK_ALIGN_LEFT, false);
  }
  else if (m->title) {
    BKRect tr = bk_rect(n->x + p, n->y + p, n->w - 2 * p, th);
    uchar tc[4];
    memcpy(tc, bk_theme.menu_back.text, 4);
    bk_text_in(&tr, m->title, tc, BK_ALIGN_LEFT, false);
  }
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  if (count == 0 && m->query[0]) {
    BKRect nr = bk_rect(n->x + p, n->y + p + th, n->w - 2 * p, u());
    uchar tc[4];
    memcpy(tc, mi->text, 4);
    tc[3] = 128;
    bk_text_in(&nr, "No results found", tc, BK_ALIGN_LEFT, false);
  }
  const bool icons = menu_has_icons(items, count);
  const int open_child = menu_child_row(n);
  const int ctop0 = n->y + p + th;
  const int cbot0 = n->y + n->h - p;
  int ctop, cbot;
  menu_viewport(n, &ctop, &cbot);
  const int sbw = menu_sb_w(n);
  bk_clip_push(n->x, ctop, n->w, BK_MAX(0, cbot - ctop));
  for (int i = 0; i < count; i++) {
    int ry, rh;
    menu_row_geom(n, i, &ry, &rh);
    if (ry + rh <= ctop || ry >= cbot) {
      continue; /* outside the scrolled view */
    }
    BKMenuSpec *it = &items[i];
    BKRect row = bk_rect(n->x + p, ry, n->w - 2 * p - (sbw ? sbw + 2 : 0), rh);
    if (bk_menuspec_is_sep(it)) {
      float c[4];
      bk_rgba_alpha(mi->text, 0.15f, c);
      bk_fill_f(row.xmin + bk_pad(), ry + rh / 2, bk_rw(&row) - 2 * bk_pad(), 1, c);
      continue;
    }
    int st = it->enabled ? 0 : ST_DISABLED;
    if ((i == n->hot || i == open_child) && it->enabled) {
      st |= ST_HOVER;
    }
    if (m->current && strcmp(it->text, m->current) == 0) {
      st |= ST_ACTIVE_DEFAULT; /* the current enum value */
    }
    BKWCol w;
    bk_widget_state_menu_item(&w, mi, st);
    BKRect wr = row;
    if (st & (ST_HOVER | ST_ACTIVE_DEFAULT)) {
      bk_widget_menu_itembut(&w, &wr);
    }
    float tx = row.xmin + bk_pad();
    if (icons) {
      const float cx = tx + bk_icon_size() * 0.5f - 0.1f * uu;
      if (it->checked >= 0) {
        menu_check_icon(cx, ry + rh * 0.5f, it->checked > 0);
      }
      else if (it->icon) {
        bk_icon(it->icon, cx, ry + rh * 0.5f, NULL, it->enabled ? 1.0f : 0.5f, 0);
      }
      tx += bk_icon_size() + 0.2f * uu;
    }
    bk_clip_push(row.xmin, row.ymin, bk_rw(&row), rh);
    BKRect lr = bk_rect(row.xmin, ry, bk_rw(&row), rh);
    menu_text_path(tx, bk_text_baseline(&lr), ry + rh * 0.5f, it->text, w.text);
    if (it->shortcut) {
      uchar sc[4];
      memcpy(sc, w.text, 4);
      sc[3] = (uchar)(sc[3] * 0.55f);
      const float sw = bk_text_width(it->shortcut, -1, false);
      bk_text(row.xmax - bk_pad() - sw - (it->nsub ? uu : 0), bk_text_baseline(&lr), it->shortcut,
              -1, sc, false);
    }
    bk_clip_pop();
    if (it->nsub) {
      uchar ac[4];
      memcpy(ac, w.text, 4);
      ac[3] = (uchar)(ac[3] * 0.8f);
      bk_icon(bk_icons_lookup("RIGHTARROW"), row.xmax - 0.5f * uu, ry + rh * 0.5f, ac, 1.0f,
              0.6f * uu);
    }
  }
  bk_clip_pop();

  if (m->scrollable && m->scrollbar) {
    int top, track, ty, th;
    menu_sb_geom(n, &top, &track, &ty, &th);
    const int x = menu_sb_x(n), w = menu_sb_w(n);
    float c[4];
    bk_rgba_alpha(mi->text, 0.08f, c);
    bk_fill_f(x, top, w, track, c);
    bk_rgba_alpha(mi->text, (m->sb_hot || m->sb_drag) ? 0.55f : 0.38f, c);
    bk_fill_f(x + 1, ty + 1, BK_MAX(1, w - 2), BK_MAX(1, th - 2), c);
  }
  else if (menu_scroll_arrows(n)) {
    /* Blender's scroll arrows at the clipped ends, in the menu's text colour. */
    bool at_top, at_bottom;
    menu_clip_flags(n, &at_top, &at_bottom);
    const int band = menu_arrow_band();
    const float cx = (float)n->x + (float)n->w * 0.5f;
    float ac[4];
    bk_rgba(bk_theme.menu_back.text, ac);
    if (at_top) {
      bk_tria(cx, (float)ctop0 + (float)band * 0.5f, 't', ac, 0.15f * uu);
    }
    if (at_bottom) {
      bk_tria(cx, (float)cbot0 - (float)band * 0.5f, 'v', ac, 0.15f * uu);
    }
  }
}

/* Search results read "Menu > Item" (UI_MENU_ARROW_SEP). The UI font has no
 * U+25B8, so the separators are drawn as small triangles (Blender's glyph). */
static void menu_text_path(float x, float baseline, float cy, const char *s, const uchar c[4])
{
  static const char sep[] = " \xe2\x96\xb8 ";
  const int sl = (int)sizeof(sep) - 1;
  float fc[4];
  bk_rgba(c, fc);
  for (;;) {
    const char *hit = strstr(s, sep);
    const int len = hit ? (int)(hit - s) : (int)strlen(s);
    bk_text(x, baseline, s, len, c, false);
    if (!hit) {
      return;
    }
    x += bk_text_width(s, len, false);
    const float gap = bk_text_width(" ", 1, false), tri = 0.3f * bk_font_size();
    bk_tria(x + gap + tri * 0.4f, cy, 'h', fc, tri * 0.5f);
    x += 2.0f * gap + tri;
    s = hit + sl;
  }
}

static void menu_free(BKNode *n)
{
  MenuData *m = MENU(n);
  bk_menuspec_free(m->all, m->nall);
  bk_menuspec_free(m->filtered, m->nfiltered);
  free(m->title);
  free(m->current);
  free(m);
}

void bk_menu_on_open(BKNode *menu)
{
  if (menu && menu->cls == &bk_cls_menu && MENU(menu)) {
    menu->scroll = 0;
    MENU(menu)->fresh = false;
    MENU(menu)->arrow_hot = 0;
    MENU(menu)->scroll_next = 0.0;
    MENU(menu)->arrow_press = false;
  }
}

void bk_menu_on_close(BKNode *menu)
{
  if (menu && menu->cls == &bk_cls_menu && MENU(menu)) {
    MENU(menu)->fresh = false;
    MENU(menu)->arrow_hot = 0;
    MENU(menu)->scroll_next = 0.0;
    MENU(menu)->arrow_press = false;
  }
}

/* A menu's own properties: "scrollbar" swaps Blender's clip arrows for a thin
 * scrollbar (0, the default, keeps Blender's look). */
static int menu_set_num(BKNode *n, const char *key, double v)
{
  if (n->cls != &bk_cls_menu || !MENU(n) || strcmp(key, "scrollbar") != 0) {
    return 0;
  }
  MenuData *m = MENU(n);
  const bool on = v != 0.0;
  if (m->scrollbar != on) {
    m->scrollbar = on;
    m->arrow_hot = 0;
    m->scroll_next = 0.0;
    bk_invalidate(n);
  }
  return 1;
}

static int menu_get_num(BKNode *n, const char *key, double *r_v)
{
  if (n->cls != &bk_cls_menu || !MENU(n) || strcmp(key, "scrollbar") != 0) {
    return 0;
  }
  *r_v = MENU(n)->scrollbar ? 1.0 : 0.0;
  return 1;
}

/* Accessibility (a11y/a11y.c): the rows as menu items, and a reader picking or focusing one. */
static bool menu_a11y_item(BKNode *n, int i, BKA11yNode *r)
{
  int count;
  BKMenuSpec *items = menu_items(n, &count);
  if (i >= count) {
    return false;
  }
  const BKMenuSpec *it = &items[i];
  if (bk_menuspec_is_sep(it)) {
    return true; /* generic: not shown */
  }
  r->role = it->checked >= 0 ? BK_ROLE_MENU_ITEM_CHECKBOX : BK_ROLE_MENU_ITEM;
  r->name = it->text;
  r->description = it->shortcut;
  r->flags = BK_A11Y_CLICKABLE | BK_A11Y_FOCUSABLE | (it->enabled ? 0 : BK_A11Y_DISABLED);
  if (it->checked >= 0) {
    r->flags |= BK_A11Y_CHECKABLE | (it->checked ? BK_A11Y_CHECKED : 0);
  }
  if (it->nsub) {
    r->flags |= BK_A11Y_POPUP | BK_A11Y_EXPANDABLE |
                (menu_child_row(n) == i ? BK_A11Y_EXPANDED : 0);
  }
  int rr[4];
  BK_menu_row_rect(n, i, rr);
  r->x = (float)rr[0];
  r->y = (float)rr[1];
  r->w = (float)rr[2];
  r->h = (float)rr[3];
  return true;
}

static int menu_a11y_do(BKNode *n, int item, int action)
{
  if (item < 0) {
    return 0;
  }
  if (action == BK_A11Y_CLICK || action == BK_A11Y_EXPAND) {
    menu_pick(n, item);
    return 1;
  }
  if (action == BK_A11Y_FOCUS) {
    n->hot = item;
    menu_ensure_hot(n);
    bk_invalidate(n);
    return 1;
  }
  return 0;
}

const BKClass bk_cls_menu = {.name = "menu", .a11y_role = BK_ROLE_MENU,
                             .a11y_item = menu_a11y_item,
                             .a11y_do = menu_a11y_do,
                             .flags = CLS_INTERACTIVE | CLS_POPUP,
                             .free_ext = menu_free,
                             .measure = menu_measure,
                             .draw = menu_draw,
                             .press = menu_press,
                             .release = menu_release,
                             .move = menu_move,
                             .leave = menu_leave,
                             .drag = menu_drag,
                             .wheel = menu_wheel,
                             .key = menu_key,
                             .set_num = menu_set_num,
                             .get_num = menu_get_num};

BKNode *bk_menu_new(const BKMenuSpec *items, int n, const char *title, const char *current)
{
  BKNode *menu = bk_node_new_cls(&bk_cls_menu);
  MenuData *m = (MenuData *)calloc(1, sizeof(MenuData));
  place_init(&m->place);
  m->all = bk_menuspec_copy(items, n);
  m->nall = n;
  m->title = title ? bk_strdup(title) : NULL;
  m->current = current ? bk_strdup(current) : NULL;
  m->from_row = -1;
  menu->ext = m;
  menu->hot = -1;
  if (current) {
    for (int i = 0; i < n; i++) {
      if (!bk_menuspec_is_sep(&items[i]) && strcmp(items[i].text, current) == 0) {
        menu->hot = i;
      }
    }
  }
  return menu;
}

void BK_open_menu(BKContext *ctx, BKNode *owner, const BKMenuSpec *items, int n, const char *title,
                  int at_x, int at_y)
{
  BKNode *menu = bk_menu_new(items, n, title, NULL);
  if (at_x > PLACE_NONE && at_y > PLACE_NONE && (at_x || at_y)) {
    MENU(menu)->place.at_x = at_x;
    MENU(menu)->place.at_y = at_y;
  }
  bk_open_popup(ctx, menu, owner ? owner : ctx->root, NULL);
}

int BK_menu_row_count(BKNode *menu)
{
  int count = 0;
  if (menu->cls == &bk_cls_menu || menu->cls == &bk_cls_pie) {
    menu_items(menu, &count);
  }
  return count;
}

void BK_menu_row_rect(BKNode *menu, int i, int r[4])
{
  if (menu->cls == &bk_cls_pie) {
    BKRect rr = pie_item_rect_pub(menu, i);
    r[0] = rr.xmin;
    r[1] = rr.ymin;
    r[2] = bk_rw(&rr);
    r[3] = bk_rh(&rr);
    return;
  }
  int ry, rh;
  menu_row_geom(menu, i, &ry, &rh);
  r[0] = menu->x + menu_pad_n(menu);
  r[1] = ry;
  r[2] = menu->w - 2 * menu_pad_n(menu);
  r[3] = rh;
}

const char *BK_menu_row_text(BKNode *menu, int i)
{
  int count = 0;
  BKMenuSpec *items = menu_items(menu, &count);
  return (i >= 0 && i < count) ? items[i].text : "";
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Pie menu (Blender order: W, E, S, N, NW, NE, SW, SE)
 * \{ */

/* RadialDirection (interface_intern.hh: N=0, NE, E, SE, S, SW, W, NW, clockwise) of the
 * i-th item (radial_dir_order) and radial_dir_to_angle in degrees, y-up. */
static const int g_pie_rdir[8] = {6, 2, 4, 0, 7, 1, 5, 3};
static const short g_pie_angle[8] = {90, 45, 0, 315, 270, 225, 180, 135};

/* pie_menu_begin / pie_handler (interface_handlers.cc): U.pie_tap_timeout (20 cs) and
 * PIE_CLICK_THRESHOLD_SQ (interface_intern.hh). */
#define PIE_TAP_TIMEOUT_S 0.2
#define PIE_MAX_ITEMS 8
#define PIE_ANIMATION_TIMEOUT_S 0.06 /* U.pie_animation_timeout (6 cs) */
#define PIE_CLICK_THRESHOLD_SQ 50.0f

typedef struct PieData {
  MenuData menu; /* items in menu.all */
  float cx, cy;
  int at_x, at_y;
  int init_x, init_y; /* pie_center_init: the pointer at open */
  float dir[2];       /* pie_data->pie_dir: normalized pointer direction, y-up */
  bool dir_valid;     /* !(flags & PIE_INVALID_DIR) */
  bool click_style;   /* PIE_CLICK_STYLE: pick on click, not on the key release */
  bool drag_style;    /* PIE_DRAG_STYLE: moved, so a quick release still picks */
  char key[32];       /* pie_data->event_type: the key that opened the pie */
  char accel[PIE_MAX_ITEMS]; /* Button.menu_key: 'a' .. 'z', or 0 */
  double opened;      /* bk_time at open (the scroll timer's time_duration) */
} PieData;

#define PIE(n) ((PieData *)(n)->ext)

/* button_pie_dir: unit vector of a RadialDirection, y-up. */
static void pie_rdir_vec(int rdir, float r_vec[2])
{
  const float a = g_pie_angle[rdir] * (float)M_PI / 180.0f;
  r_vec[0] = cosf(a);
  r_vec[1] = sinf(a);
}

static float pie_radius(void)
{
  return 100.0f * bk_scale_fac; /* U.pie_menu_radius * UI_SCALE_FAC */
}

static float pie_threshold(void)
{
  return 12.0f * bk_scale_fac; /* U.pie_menu_threshold * UI_SCALE_FAC */
}

/* LayoutRadial::resolve_impl: buttons are 1.5x taller and 1.5 units wider, placed on a circle of
 * pie_menu_radius; x factor aligns E items' left / W items' right edge to the circle, y factor
 * puts the N item's bottom and the S item's top edge on it (others centered). */
static BKRect pie_item_rect(BKNode *n, int i)
{
  PieData *pd = PIE(n);
  const BKMenuSpec *it = &pd->menu.all[i];
  const float uu = (float)u();
  float w = bk_text_width(it->text, -1, false) + 2 * bk_pad() +
            (it->icon ? bk_icon_size() + 0.3f * uu : 0);
  w = BK_MAX(w, 3 * uu) + 1.5f * uu;
  const float h = 1.5f * uu;
  float vec[2];
  pie_rdir_vec(g_pie_rdir[i], vec);
  const float fx = vec[0] > 0.01f ? 0.0f : (vec[0] < -0.01f ? -1.0f : -0.5f);
  const float fy = vec[1] > 0.99f ? 0.0f : (vec[1] < -0.99f ? -1.0f : -0.5f);
  /* pie_handler's animation: the item's center moves out from the pie center by n->anim */
  const float fac = n->anim;
  const float x = pd->cx + (vec[0] * pie_radius() + (fx + 0.5f) * w) * fac - 0.5f * w;
  const float y_up = (vec[1] * pie_radius() + (fy + 0.5f) * h) * fac - 0.5f * h;
  return bk_rect((int)x, (int)(pd->cy - y_up - h), (int)w, (int)h);
}

static BKRect pie_item_rect_pub(BKNode *n, int i)
{
  return pie_item_rect(n, i);
}

/* but_isect_pie_seg (interface_query.cc): an item owns the pointer direction when it lies within
 * 45 degrees and is closer than the adjacent direction (8th if that item exists, else 4th). */
static bool pie_isect_seg(PieData *pd, int i, int mask)
{
  if (!pd->dir_valid) {
    return false;
  }
  const float angle_4th_cos = (float)M_SQRT1_2, angle_8th_cos = 0.9238795f, eps = 1e-4f;
  const int rd = g_pie_rdir[i];
  float bd[2], ad[2];
  pie_rdir_vec(rd, bd);
  const float c = bd[0] * pd->dir[0] + bd[1] * pd->dir[1];
  if (c < angle_4th_cos - eps) {
    return false;
  }
  if (c > angle_8th_cos + eps) {
    return true;
  }
  /* angle_signed_v2v2(but_dir, pie_dir) < 0 -> previous (counter-clockwise) neighbours */
  const float perp = bd[1] * pd->dir[0] - bd[0] * pd->dir[1];
  const bool prev = atan2f(perp, c) < 0.0f;
  const int adj8 = prev ? (rd + 7) % 8 : (rd + 1) % 8;
  const int adj4 = prev ? (adj8 + 7) % 8 : (adj8 + 1) % 8;
  const int adj = (mask & (1 << adj8)) ? adj8 : adj4;
  pie_rdir_vec(adj, ad);
  const float ca = ad[0] * pd->dir[0] + ad[1] * pd->dir[1];
  if (c == ca) {
    return rd > adj;
  }
  return c > ca;
}

/* ui_block_calc_pie_segment + ui_but_find_mouse_over: no item inside the
 * pie_menu_threshold dead zone, otherwise the item owning the pointer direction. */
static int pie_dir_hot(BKNode *n, int x, int y)
{
  PieData *pd = PIE(n);
  const int count = pd->menu.nall;
  const float dx = x - pd->cx, dy = pd->cy - y; /* y-up */
  const float len = hypotf(dx, dy);
  pd->dir_valid = len >= pie_threshold();
  if (len > 0.0f) {
    pd->dir[0] = dx / len;
    pd->dir[1] = dy / len;
  }
  int mask = 0;
  for (int i = 0; i < count; i++) {
    mask |= 1 << g_pie_rdir[i];
  }
  for (int i = 0; i < count; i++) {
    if (pie_isect_seg(pd, i, mask)) {
      return i;
    }
  }
  return -1;
}

static void pie_arrange(BKNode *n)
{
  PieData *pd = PIE(n);
  const float r = pie_radius(), uu = (float)u();
  const float mx = r + 6 * uu, my = r + 2.5f * uu;
  const float ax = pd->at_x > PLACE_NONE ? pd->at_x : n->w * 0.5f;
  const float ay = pd->at_y > PLACE_NONE ? pd->at_y : n->h * 0.5f;
  pd->cx = BK_MAX(mx, BK_MIN(n->w - mx, ax));
  pd->cy = BK_MAX(my, BK_MIN(n->h - my, ay));
}

static BKNode *pie_hit(BKNode *n, int x, int y)
{
  return n; /* modal: owns the whole window while open */
}

static void pie_pick(BKNode *n, int i)
{
  PieData *pd = PIE(n);
  BKContext *ctx = bk_ctx(n);
  if (!ctx) {
    return;
  }
  if (i < 0 || i >= pd->menu.nall || !pd->menu.all[i].enabled) {
    BK_close_popups(ctx);
    return;
  }
  if (pd->menu.all[i].nsub) {
    /* pie_menu_level_invoke / wm.call_menu_pie: the sub-pie opens at the pointer, titled by its
     * item. Copied first: closing the pie frees its items. */
    const int nsub = pd->menu.all[i].nsub;
    BKMenuSpec *sub = bk_menuspec_copy(pd->menu.all[i].sub, nsub);
    char *title = bk_strdup(pd->menu.all[i].text);
    BK_close_popups(ctx);
    BK_open_pie(ctx, sub, nsub, title, PLACE_NONE, PLACE_NONE);
    bk_menuspec_free(sub, nsub);
    free(title);
    return;
  }
  void (*fn)(void *) = pd->menu.all[i].fn;
  void *data = pd->menu.all[i].data, *ref = pd->menu.all[i].ref;
  bk_retain(ref);
  BK_close_popups(ctx);
  if (fn) {
    fn(data);
  }
  else if (ref && ctx->host.emit) {
    ctx->host.emit(ctx->host.data, NULL, BK_EV_CALL, ref, 0, 0);
  }
  bk_release(ref);
}

static int pie_move(BKNode *n, BKEvent *e)
{
  PieData *pd = PIE(n);
  const float ix = (float)(e->x - pd->init_x), iy = (float)(e->y - pd->init_y);
  if (!pd->click_style && ix * ix + iy * iy > PIE_CLICK_THRESHOLD_SQ) {
    pd->drag_style = true;
  }
  const bool was_valid = pd->dir_valid;
  const int hot = pie_dir_hot(n, e->x, e->y);
  /* the center sector tracks the pointer direction, so redraw whenever it is shown */
  if (hot != n->hot || pd->dir_valid || was_valid) {
    n->hot = hot;
    bk_invalidate(n);
    return 1;
  }
  return 0;
}

/* draw_disk_shaded (interface_widgets.cc, unshaded): an annulus sector from `start` spanning
 * `angle` radians (y-up, like BL), as one even-odd polygon. */
static void pie_draw_disk(
    float cx, float cy, float start, float angle, float r_in, float r_out, const float c[4])
{
  enum { SUBD = 40 };
  float pts[2 * (SUBD + 1)][2];
  for (int i = 0; i <= SUBD; i++) {
    const float a = start + angle * i / SUBD;
    pts[i][0] = cx + r_out * cosf(a);
    pts[i][1] = cy - r_out * sinf(a);
    pts[2 * SUBD + 1 - i][0] = cx + r_in * cosf(a);
    pts[2 * SUBD + 1 - i][1] = cy - r_in * sinf(a);
  }
  bk_polygon((const float(*)[2])pts, 2 * (SUBD + 1), c);
}

static int pie_press(BKNode *n, BKEvent *e)
{
  pie_pick(n, pie_dir_hot(n, e->x, e->y));
  return 1;
}

static int pie_key(BKNode *n, BKEvent *e)
{
  PieData *pd = PIE(n);
  if (!pd->click_style && bk_keysym_is(e->keysym, pd->key)) {
    return 1; /* auto-repeat of the held pie key */
  }
  /* CASE_NUM_TO_DIR: the number keys are the numpad's directions (5 is the centre) */
  static const int num_rdir[10] = {-1, 5, 4, 3, 6, -1, 2, 7, 0, 1};
  if (e->text && e->text[0] >= '1' && e->text[0] <= '9' && !e->text[1]) {
    const int rdir = num_rdir[e->text[0] - '0'];
    for (int i = 0; i < pd->menu.nall; i++) {
      if (rdir >= 0 && g_pie_rdir[i] == rdir) {
        pie_pick(n, i); /* block_pie_dir_activate */
        return 1;
      }
    }
    return 1;
  }
  /* EVT_AKEY .. EVT_ZKEY with no modifier but Alt: the item with that menu key */
  if (e->text && isalpha((uchar)e->text[0]) && !e->text[1] && !(e->mods & (BK_SHIFT | BK_CTRL))) {
    for (int i = 0; i < pd->menu.nall; i++) {
      if (pd->accel[i] == tolower((uchar)e->text[0])) {
        pie_pick(n, i);
        return 1;
      }
    }
    return 1;
  }
  if (bk_keysym_is(e->keysym, "Return") || bk_keysym_is(e->keysym, "KP_Enter")) {
    pie_pick(n, n->hot);
    return 1;
  }
  return 0;
}

/* pie_handler, event_type release: a quick tap without a drag keeps the pie open as a click
 * pie, a later release picks the item in the pointer direction (none: cancel). */
static int pie_key_up(BKNode *n, BKEvent *e)
{
  PieData *pd = PIE(n);
  if (pd->click_style || !bk_keysym_is(e->keysym, pd->key)) {
    return 0;
  }
  if (bk_time() - pd->opened < PIE_TAP_TIMEOUT_S && !pd->drag_style) {
    pd->click_style = true;
    return 1;
  }
  pie_pick(n, pie_dir_hot(n, e->x, e->y));
  return 1;
}

/* menu_block_set_keyaccels (interface.cc): the first free first letter of a word, then in a
 * second pass any free letter. */
static void pie_set_keyaccels(PieData *pd)
{
  unsigned mask = 0;
  for (int pass = 0; pass < 2; pass++) {
    for (int i = 0; i < pd->menu.nall; i++) {
      const char *s = pd->menu.all[i].text;
      if (pd->accel[i] || !s || !s[0] || !strcmp(s, "-")) {
        continue;
      }
      do {
        const int c = tolower((uchar)*s);
        if (c >= 'a' && c <= 'z' && !(mask & 1u << (c - 'a'))) {
          mask |= 1u << (c - 'a');
          pd->accel[i] = (char)c;
          break;
        }
        if (pass == 0) { /* first pass: skip to the next word */
          while (isalpha((uchar)*s)) {
            s++;
          }
          if (*s) {
            s++;
          }
        }
        else {
          s++;
        }
      } while (*s);
    }
  }
}

/* widget_draw_text: the accelerator's position in the text, upper case first; -1 none. */
static int pie_accel_index(const char *text, char accel)
{
  const char *p = accel ? strchr(text, accel - 32) : NULL;
  p = p ? p : (accel ? strchr(text, accel) : NULL);
  return p ? (int)(p - text) : -1;
}

static void pie_draw(BKNode *n)
{
  PieData *pd = PIE(n);
  const float uu = (float)u();
  float c[4];
  /* draw_pie_center (interface_widgets.cc): ring between pie_menu_threshold and threshold + 7
   * filled with wcol_pie_menu.inner, the pointer direction's sector in inner_sel (PI/4 wide when
   * the menu mixes axis-aligned and diagonal items, else PI/2), outline circles. */
  const float r_in = pie_threshold(), r_out = (12.0f + 7.0f) * bk_scale_fac;
  bk_rgba(bk_theme.pie_menu.inner, c);
  pie_draw_disk(pd->cx, pd->cy, 0.0f, 2.0f * (float)M_PI, r_in, r_out, c);
  if (pd->dir_valid) {
    int mask = 0;
    for (int i = 0; i < pd->menu.nall; i++) {
      mask |= 1 << g_pie_rdir[i];
    }
    const bool has_aligned = (mask & 0x55) != 0, has_diagonal = (mask & 0xAA) != 0;
    const float range = (has_aligned && has_diagonal) ? (float)M_PI_4 : (float)M_PI_2;
    const float angle = atan2f(pd->dir[1], pd->dir[0]);
    bk_rgba(bk_theme.pie_menu.inner_sel, c);
    pie_draw_disk(pd->cx, pd->cy, angle - range / 2.0f, range, r_in, r_out, c);
  }
  bk_rgba(bk_theme.pie_menu.outline, c);
  bk_ring(pd->cx, pd->cy, r_in, c, 1.0f);
  bk_ring(pd->cx, pd->cy, r_out, c, 1.0f);
  if (pd->menu.title) {
    /* LayoutRootPieMenu::resolve_impl: title bottom at threshold + 9 above the center */
    const float tw = bk_text_width(pd->menu.title, -1, false) + 2 * bk_pad();
    BKRect tr = bk_rect((int)(pd->cx - tw * 0.5f),
                        (int)(pd->cy - (12.0f + 9.0f) * bk_scale_fac - uu), (int)tw, (int)uu);
    bk_widget_menu_back(&tr, CNR_ALL);
    bk_text_in(&tr, pd->menu.title, bk_theme.menu_back.text, BK_ALIGN_CENTER, false);
  }
  for (int i = 0; i < pd->menu.nall; i++) {
    BKRect r = pie_item_rect(n, i);
    const BKMenuSpec *it = &pd->menu.all[i];
    int st = (i == n->hot ? ST_HOVER : 0) | (it->enabled ? 0 : ST_DISABLED);
    BKWCol w = bk_theme.pie_menu;
    /* widget_state_pie_menu_item */
    if (st & ST_HOVER) {
      memcpy(w.text, w.text_sel, 3);
      memcpy(w.inner, w.item, 4);
    }
    if (n->anim < 1.0f) { /* widget_menu_pie_itembut: alphafac while the pie animates */
      uchar *alpha[] = {&w.inner[3], &w.inner_sel[3], &w.item[3],
                        &w.text[3],  &w.text_sel[3],  &w.outline[3]};
      for (int k = 0; k < (int)(sizeof(alpha) / sizeof(*alpha)); k++) {
        *alpha[k] = (uchar)(*alpha[k] * n->anim);
      }
    }
    else {
      bk_shadow(&r, bk_widget_radius(&w));
    }
    BKRect wr = r;
    bk_widget_but(&w, &wr, 0, CNR_ALL);
    bk_text_underline(it->text ? pie_accel_index(it->text, pd->accel[i]) : -1);
    if (it->icon && it->text && it->text[0]) {
      /* BUT_ICON_LEFT pie item (widget_draw_text_icon): rect.xmin += 0.3 * widget_unit, icon
       * at xmin + 4 * scale, text centered in the space after icon_size + 2 * scale. */
      const float is = (float)bk_icon_size(), x0 = r.xmin + 0.3f * uu;
      bk_icon(it->icon, x0 + 4.0f * bk_scale_fac + is * 0.5f, r.ymin + bk_rh(&r) * 0.5f, NULL,
              it->enabled ? 1.0f : 0.5f, 0);
      BKRect tr = r;
      tr.xmin = (int)(x0 + is + 2.0f * bk_scale_fac);
      bk_text_in(&tr, it->text, w.text, BK_ALIGN_CENTER, false);
    }
    else {
      bk_text_icon(&r, it->text, it->icon, w.text, BK_ALIGN_CENTER, it->enabled);
    }
    bk_text_underline(-1);
  }
}

static void pie_free(BKNode *n)
{
  PieData *pd = PIE(n);
  bk_menuspec_free(pd->menu.all, pd->menu.nall);
  free(pd->menu.title);
  free(pd);
}

const BKClass bk_cls_pie = {.name = "pie", .a11y_role = BK_ROLE_MENU,
                            .flags = CLS_INTERACTIVE | CLS_POPUP,
                            .anim_time = PIE_ANIMATION_TIMEOUT_S,
                            .free_ext = pie_free,
                            .arrange = pie_arrange,
                            .draw = pie_draw,
                            .hit = pie_hit,
                            .press = pie_press,
                            .move = pie_move,
                            .key = pie_key,
                            .key_up = pie_key_up};

void BK_open_pie(
    BKContext *ctx, const BKMenuSpec *items, int n, const char *title, int at_x, int at_y)
{
  const bool at = at_x > PLACE_NONE && at_y > PLACE_NONE;
  /* pie_menu_level_create: past PIE_MAX_ITEMS, the last slot is "More" with the rest */
  BKMenuSpec level[PIE_MAX_ITEMS];
  if (n > PIE_MAX_ITEMS) {
    memcpy(level, items, sizeof(BKMenuSpec) * (PIE_MAX_ITEMS - 1));
    level[PIE_MAX_ITEMS - 1] = (BKMenuSpec){.text = "More",
                                            .icon = BK_icon_id("PLUS"),
                                            .checked = -1,
                                            .enabled = 1,
                                            .sub = items + PIE_MAX_ITEMS - 1,
                                            .nsub = n - (PIE_MAX_ITEMS - 1)};
    items = level;
    n = PIE_MAX_ITEMS;
  }
  BKNode *pie = bk_node_new_cls(&bk_cls_pie);
  PieData *pd = (PieData *)calloc(1, sizeof(PieData));
  place_init(&pd->menu.place);
  pd->menu.all = bk_menuspec_copy(items, n);
  pd->menu.nall = n;
  pie_set_keyaccels(pd);
  pd->menu.title = title ? bk_strdup(title) : NULL;
  pd->at_x = at ? at_x : ctx->pointer_x;
  pd->at_y = at ? at_y : ctx->pointer_y;
  pd->init_x = ctx->pointer_x;
  pd->init_y = ctx->pointer_y;
  /* pie_menu_begin: opened while a key is down, its release picks; else click style */
  snprintf(pd->key, sizeof(pd->key), "%s", ctx->key_held);
  pd->click_style = !pd->key[0];
  pd->opened = bk_time();
  pie->ext = pd;
  pie->hot = -1;
  pie->anim = 0.0f; /* items grow out of the center (none with reduced motion) */
  bk_open_popup(ctx, pie, ctx->root, NULL);
  bk_anim_start(pie);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Popover panel (holds the Popover's body while open)
 * \{ */

typedef struct PopoverData {
  BKPopupPlace place;
} PopoverData;

static int popover_pad(void)
{
  return 2 * bk_iround(0.2f * u());
}

static void popover_panel_measure(BKNode *n, int *rw, int *rh)
{
  int bw = 0, bh = 0;
  if (n->nkids) {
    bk_natural(n->kids[0], &bw, &bh);
  }
  const int p = popover_pad();
  *rw = BK_MAX(bw, 10 * u()) + 2 * p;
  *rh = bh + 2 * p;
}

static void popover_panel_arrange(BKNode *n)
{
  const int p = popover_pad();
  if (n->nkids) {
    bk_arrange(n->kids[0], n->x + p, n->y + p, n->w - 2 * p, n->h - 2 * p);
  }
}

static BKNode *popover_panel_hit(BKNode *n, int x, int y)
{
  BKNode *f = n->nkids ? bk_hit(n->kids[0], x, y) : NULL;
  return f ? f : n;
}

static void popover_panel_draw(BKNode *n)
{
  BKRect r = bk_node_rect(n);
  bk_widget_menu_back(&r, CNR_ALL);
}

static void popover_panel_free(BKNode *n)
{
  free(n->ext);
}

const BKClass bk_cls_popover_panel = {.name = "popover_panel", .a11y_role = BK_ROLE_DIALOG,
                                      .flags = CLS_INTERACTIVE | CLS_POPUP,
                                      .free_ext = popover_panel_free,
                                      .measure = popover_panel_measure,
                                      .arrange = popover_panel_arrange,
                                      .draw = popover_panel_draw,
                                      .hit = popover_panel_hit};

BKNode *bk_popover_panel_new(BKNode *owner, BKNode *body)
{
  BKNode *p = bk_node_new_cls(&bk_cls_popover_panel);
  PopoverData *d = (PopoverData *)calloc(1, sizeof(PopoverData));
  place_init(&d->place);
  p->ext = d;
  /* borrow the body (it stays owned by the popover button) */
  p->kids = (BKNode **)malloc(sizeof(BKNode *));
  p->kids[0] = body;
  p->nkids = 1;
  p->capkids = 1;
  body->parent = p;
  return p;
}

/** \} */
