/* BUI Lua binding: BKWindow userdata.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "bui_internal.h"
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Window methods                                                     */
/* ------------------------------------------------------------------ */

static int l_win_show(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) BK_window_show(wud->win);
  return 0;
}

static void retire_callbacks(lua_State *L, luabui_Window *wud);

static int l_win_close(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) {
    BK_window_close(wud->win);
    retire_callbacks(L, wud); /* a closed window gets no more callbacks: don't keep the userdata alive for them */
  }
  return 0;
}

static int l_win_is_open(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  lua_pushboolean(L, wud->win ? BK_window_is_open(wud->win) : 0);
  return 1;
}

static int l_win_set_title(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) BK_window_set_title(wud->win, luaL_checkstring(L, 2));
  return 0;
}

static int l_win_set_size(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) {
    int w = (int)luaL_checkinteger(L, 2);
    int h = (int)luaL_checkinteger(L, 3);
    BK_window_set_size(wud->win, w, h);
  }
  return 0;
}

static int l_win_get_size(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (!wud->win) return 0;
  int w, h;
  BK_window_get_size(wud->win, &w, &h);
  lua_pushinteger(L, w);
  lua_pushinteger(L, h);
  return 2;
}

static int l_win_render_now(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) BK_window_render_now(wud->win);
  return 0;
}

static int l_win_timer(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) {
    int ms = (int)luaL_checkinteger(L, 2);
    lua_pushinteger(L, BK_window_timer(wud->win, ms));
    return 1;
  }
  return 0;
}

static int l_win_cancel_timer(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) BK_window_cancel_timer(wud->win, (int)luaL_checkinteger(L, 2));
  return 0;
}

static int l_win_set_gpu(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) BK_window_set_gpu(wud->win, (int)lua_toboolean(L, 2));
  return 0;
}

static int l_win_handle(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) {
    lua_pushlightuserdata(L, BK_window_handle(wud->win));
    return 1;
  }
  return 0;
}

static int l_win_wm(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (!wud->win) return 0;
  const char *key = luaL_checkstring(L, 2);
  double a = luaL_optnumber(L, 3, 0);
  double b = luaL_optnumber(L, 4, 0);
  BK_window_wm(wud->win, key, a, b);
  return 0;
}

static int l_win_wm_get(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (!wud->win) return 0;
  double a, b;
  if (BK_window_wm_get(wud->win, luaL_checkstring(L, 2), &a, &b)) {
    lua_pushnumber(L, a);
    lua_pushnumber(L, b);
    return 2;
  }
  return 0;
}

static int l_win_pixel(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (!wud->win) return 0;
  int x = (int)luaL_checkinteger(L, 2);
  int y = (int)luaL_checkinteger(L, 3);
  BuiRaster *r = BK_window_raster(wud->win);
  if (!r) return 0;
  int rw = BUI_raster_width(r), rh = BUI_raster_height(r);
  if (x < 0 || y < 0 || x >= rw || y >= rh) {
    return luaL_error(L, "pixel (%d, %d) out of bounds (%dx%d)", x, y, rw, rh);
  }
  const uint32_t *pixels = BUI_raster_pixels(r);
  if (!pixels) return luaL_error(L, "the frame could not be read back from the GPU");
  const uint32_t p = pixels[(size_t)y * rw + x];
  lua_pushinteger(L, (p >> 16) & 255);
  lua_pushinteger(L, (p >> 8) & 255);
  lua_pushinteger(L, p & 255);
  return 3;
}

/* win:raster(): the window's BuiRaster as a lightuserdata, for bui.draw_widget
 * and a custom node's on_draw. It lives as long as the window. */
static int l_win_raster(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (!wud->win) return 0;
  lua_pushlightuserdata(L, (void *)BK_window_raster(wud->win));
  return 1;
}

static int l_win_frames(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  lua_pushinteger(L, wud->win ? BK_window_frames(wud->win) : 0);
  return 1;
}

static int l_win_gpu(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  lua_pushboolean(L, wud->win ? BK_window_gpu(wud->win) : 0);
  return 1;
}

static int l_win_request_frame(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) BK_window_request_frame(wud->win, (int)lua_toboolean(L, 2));
  return 0;
}

/* ------------------------------------------------------------------ */
/* Callbacks                                                           */
/* ------------------------------------------------------------------ */

/* Call the Lua function in registry slot `ref` with the window itself (the userdata the script holds,
 * not a copy of it: a copy would be collected on its own and take the window with it). Returns its
 * result as a boolean, or `fallback` when there is no function or it raises an error (the message
 * goes to stderr: an error must not unwind through the window loop). */
static int call_window_fn(luabui_Window *wud, int ref, int fallback) {
  lua_State *L = wud->L;
  if (ref == LUA_NOREF || wud->self_ref == LUA_NOREF) return fallback;
  lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
  if (!lua_isfunction(L, -1)) {
    lua_pop(L, 1);
    return fallback;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, wud->self_ref);
  wud->depth++; /* the window must stay allocated until the backend is done with it (win_release) */
  const int status = lua_pcall(L, 1, 1, 0);
  wud->depth--;
  if (status != LUA_OK) {
    const char *msg = lua_tostring(L, -1);
    fprintf(stderr, "bui: window callback: %s\n", msg ? msg : "error");
    lua_pop(L, 1);
    return fallback;
  }
  const int result = lua_toboolean(L, -1);
  lua_pop(L, 1);
  return result;
}

static int win_on_close_cb(void *data, BKWindow *win) {
  (void)win;
  luabui_Window *wud = (luabui_Window *)data;
  const int close = call_window_fn(wud, wud->on_close_ref, 1) ? 1 : 0; /* true closes, false keeps it open */
  if (close) {
    retire_callbacks(wud->L, wud); /* the user closed it: let the script's window be collected */
  }
  return close;
}

static void win_on_frame_cb(void *data, BKWindow *win) {
  (void)win;
  luabui_Window *wud = (luabui_Window *)data;
  call_window_fn(wud, wud->on_frame_ref, 0);
}

/* fn(win, active): the window got (true) or lost (false) the keyboard focus. */
static void win_on_focus_cb(void *data, BKWindow *win, int active) {
  (void)win;
  luabui_Window *wud = (luabui_Window *)data;
  lua_State *L = wud->L;
  if (wud->on_focus_ref == LUA_NOREF || wud->self_ref == LUA_NOREF) return;
  lua_rawgeti(L, LUA_REGISTRYINDEX, wud->on_focus_ref);
  if (!lua_isfunction(L, -1)) {
    lua_pop(L, 1);
    return;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, wud->self_ref);
  lua_pushboolean(L, active);
  wud->depth++;
  if (lua_pcall(L, 2, 0, 0) != LUA_OK) luabui_report_error(L);
  wud->depth--;
}

/* fn(win, id): a BK_window_timer fired. */
static void win_on_timer_cb(void *data, BKWindow *win, int id) {
  (void)win;
  luabui_Window *wud = (luabui_Window *)data;
  lua_State *L = wud->L;
  if (wud->on_timer_ref == LUA_NOREF || wud->self_ref == LUA_NOREF) return;
  lua_rawgeti(L, LUA_REGISTRYINDEX, wud->on_timer_ref);
  if (!lua_isfunction(L, -1)) {
    lua_pop(L, 1);
    return;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, wud->self_ref);
  lua_pushinteger(L, id);
  wud->depth++;
  if (lua_pcall(L, 2, 0, 0) != LUA_OK) luabui_report_error(L);
  wud->depth--;
}

/* BK_window_set_callbacks replaces them all: install the ones that have a Lua function. */
static void install_callbacks(luabui_Window *wud) {
  BKWindowCallbacks cb;
  memset(&cb, 0, sizeof(cb));
  if (wud->on_close_ref != LUA_NOREF || wud->on_frame_ref != LUA_NOREF ||
      wud->on_focus_ref != LUA_NOREF || wud->on_timer_ref != LUA_NOREF) cb.data = wud;
  if (cb.data) cb.on_close = win_on_close_cb; /* always: closing is when the callbacks' references go */
  if (wud->on_frame_ref != LUA_NOREF) cb.on_frame = win_on_frame_cb;
  if (wud->on_focus_ref != LUA_NOREF) cb.on_focus = win_on_focus_cb;
  if (wud->on_timer_ref != LUA_NOREF) cb.on_timer = win_on_timer_cb;
  BK_window_set_callbacks(wud->win, &cb);
}

/* window:on_close(fn) / window:on_frame(fn): set, or with no function clear, a callback. */
static void set_window_fn(lua_State *L, luabui_Window *wud, int *slot) {
  if (*slot != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, *slot);
    *slot = LUA_NOREF;
  }
  if (lua_isfunction(L, 2)) {
    lua_pushvalue(L, 2);
    *slot = luaL_ref(L, LUA_REGISTRYINDEX);
  }
  const int wanted = wud->on_close_ref != LUA_NOREF || wud->on_frame_ref != LUA_NOREF ||
                     wud->on_focus_ref != LUA_NOREF || wud->on_timer_ref != LUA_NOREF;
  if (wanted && wud->self_ref == LUA_NOREF) {
    lua_pushvalue(L, 1);
    wud->self_ref = luaL_ref(L, LUA_REGISTRYINDEX);
  } else if (!wanted && wud->self_ref != LUA_NOREF) {
    luaL_unref(L, LUA_REGISTRYINDEX, wud->self_ref);
    wud->self_ref = LUA_NOREF;
  }
  install_callbacks(wud);
}

static int l_win_set_on_close(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) set_window_fn(L, wud, &wud->on_close_ref);
  return 0;
}

static int l_win_set_on_frame(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) set_window_fn(L, wud, &wud->on_frame_ref);
  return 0;
}

static int l_win_set_on_focus(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) set_window_fn(L, wud, &wud->on_focus_ref);
  return 0;
}

static int l_win_set_on_timer(lua_State *L) {
  luabui_Window *wud = CHECK_WIN(L, 1);
  if (wud->win) set_window_fn(L, wud, &wud->on_timer_ref);
  return 0;
}

/* Let go of what the window used: the callbacks' functions, this userdata's own reference and, when
 * `with_ctx`, the context (which has to outlive the native window). */
static void drop_refs(lua_State *L, luabui_Window *wud, int with_ctx) {
  int *refs[] = {&wud->on_close_ref, &wud->on_timer_ref, &wud->on_frame_ref, &wud->on_focus_ref, &wud->self_ref, &wud->ctx_ref};
  const size_t n = sizeof(refs) / sizeof(refs[0]) - (with_ctx ? 0 : 1);
  for (size_t i = 0; i < n; i++) {
    if (*refs[i] != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, *refs[i]);
    *refs[i] = LUA_NOREF;
  }
}

/* The window will not call back again (it is closed or closing): take the callbacks off it and let go
 * of the functions and of this userdata's own reference, which only existed so a callback could be
 * given the window. Without that a script that sets a callback and drops its window, or lets the user
 * close it, would keep the userdata, the window and its context alive until the Lua state ends. The
 * native window and the context stay until the userdata is collected or `free()`d. */
static void retire_callbacks(lua_State *L, luabui_Window *wud) {
  if (wud->win) {
    BKWindowCallbacks none;
    memset(&none, 0, sizeof(none));
    BK_window_set_callbacks(wud->win, &none);
  }
  drop_refs(L, wud, 0);
}

/* Free the native window, then what it used. From inside one of its own callbacks the backend is
 * still using the window when this returns (it reads it again after the callback), so there it is
 * only closed, which the kit allows in a frame callback, and the memory is freed by the next
 * `free()` or the collector, once no callback is running. */
static void win_release(lua_State *L, luabui_Window *wud) {
  if (wud->win) {
    if (wud->depth > 0) {
      retire_callbacks(L, wud); /* nothing may call back into this userdata any more */
      BK_window_close(wud->win);
      wud->zombie = wud->win;
      wud->win = NULL;
      return;
    }
    BK_window_free(wud->win);
    wud->win = NULL;
  }
  if (wud->zombie && wud->depth == 0) {
    BK_window_free(wud->zombie);
    wud->zombie = NULL;
  }
  if (!wud->zombie) drop_refs(L, wud, 1);
}

static int l_win_free(lua_State *L) {
  win_release(L, CHECK_WIN(L, 1));
  return 0;
}

static int l_win_gc(lua_State *L) {
  win_release(L, (luabui_Window *)luaL_checkudata(L, 1, LUABUI_WINDOW_MT));
  return 0;
}

static int l_win_tostring(lua_State *L) {
  luabui_Window *wud = (luabui_Window *)luaL_checkudata(L, 1, LUABUI_WINDOW_MT);
  lua_pushfstring(L, "bui.Window (%p)", (void *)(wud->win ? wud->win : NULL));
  return 1;
}

/* ------------------------------------------------------------------ */
/* Registration                                                       */
/* ------------------------------------------------------------------ */

static const luaL_Reg win_methods[] = {
  {"show",         l_win_show},
  {"close",        l_win_close},
  {"is_open",      l_win_is_open},
  {"set_title",    l_win_set_title},
  {"set_size",     l_win_set_size},
  {"get_size",     l_win_get_size},
  {"render_now",   l_win_render_now},
  {"timer",        l_win_timer},
  {"cancel_timer", l_win_cancel_timer},
  {"set_gpu",      l_win_set_gpu},
  {"gpu",          l_win_gpu},
  {"request_frame", l_win_request_frame},
  {"handle",       l_win_handle},
  {"raster",       l_win_raster},
  {"pixel",        l_win_pixel},
  {"frames",       l_win_frames},
  {"wm",           l_win_wm},
  {"wm_get",       l_win_wm_get},
  {"on_close",     l_win_set_on_close},
  {"on_frame",     l_win_set_on_frame},
  {"on_focus",     l_win_set_on_focus},
  {"on_timer",     l_win_set_on_timer},
  {"free",         l_win_free},
  {"__gc",         l_win_gc},
  {"__tostring",   l_win_tostring},
  {NULL, NULL}
};

void luabui_register_window(lua_State *L) {
  luaL_newmetatable(L, LUABUI_WINDOW_MT);
  luaL_setfuncs(L, win_methods, 0);
  lua_pushvalue(L, -1);
  lua_setfield(L, -2, "__index");
  lua_pop(L, 1);
}
