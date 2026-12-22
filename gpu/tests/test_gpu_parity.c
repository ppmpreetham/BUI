/* GPU renderer parity: every raster primitive drawn by the software raster and
 * by the GPU backend must give the same pixels (within rounding). Skips (exit
 * 0) where no GPU device can be created. BUI_PARITY_PPM=dir writes both
 * frames and the difference for inspection.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "GPU_raster.h"
#include "test_gpu_api.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 480
#define H 440

/* Textured meshes (BUI_raster_mesh, the ImGui path) in the band y >= 360. */
static void meshes(BuiRaster *r)
{
  static int tex = 0, tex2 = 0;
  if (!tex) {
    /* 16 x 16 RGBA: a hard checker with alpha, plus a white texel at (0, 0)
     * like ImGui's atlas */
    static unsigned char px[16 * 16 * 4];
    for (int y = 0; y < 16; y++) {
      for (int x = 0; x < 16; x++) {
        unsigned char *p = px + (y * 16 + x) * 4;
        const int on = ((x / 4) + (y / 4)) & 1;
        p[0] = (unsigned char)(on ? 250 : 40);
        p[1] = (unsigned char)(x * 16);
        p[2] = (unsigned char)(y * 16);
        p[3] = (unsigned char)(on ? 255 : 120);
      }
    }
    tex = BUI_texture_create(16, 16, px, 0);
    /* an update after creation: GPUs must pick up the logged rectangle */
    tex2 = BUI_texture_create(8, 8, NULL, 0);
    unsigned char blk[4 * 4 * 4];
    for (int i = 0; i < 16; i++) {
      blk[i * 4 + 0] = 255;
      blk[i * 4 + 1] = 200;
      blk[i * 4 + 2] = 40;
      blk[i * 4 + 3] = 255;
    }
    BUI_texture_update(tex2, 2, 2, 4, 4, blk, 0);
  }
  /* a magnified textured quad (bilinear), 16-bit indices */
  const BuiMeshVertex q[4] = {
      {10, 365, 0, 0, 0xFFFFFFFFu}, {110, 365, 1, 0, 0xFFFFFFFFu},
      {110, 435, 1, 1, 0xFFFFFFFFu}, {10, 435, 0, 1, 0xFFFFFFFFu}};
  const uint16_t qi[6] = {0, 1, 2, 0, 2, 3};
  BUI_raster_mesh(r, q, 4, qi, 6, 0, tex, NULL, 0, 0);
  /* the same, nearest sampling, tinted, translated by the mesh offset */
  const BuiMeshVertex q2[4] = {
      {0, 0, 0, 0, 0xC0FFC080u}, {80, 0, 1, 0, 0xC0FFC080u},
      {80, 70.6f, 1, 1, 0xC0FFC080u}, {0, 70.6f, 0, 1, 0xC0FFC080u}};
  BUI_raster_mesh(r, q2, 4, qi, 6, BUI_MESH_NEAREST, tex, NULL, 120, 365);
  /* untextured gradient fan with an alpha fringe, 32-bit indices */
  const BuiMeshVertex fan[6] = {
      {250, 400, 0, 0, 0xFF2020F0u}, {290, 370, 0, 0, 0xFF20F020u},
      {300, 420, 0, 0, 0xFFF02020u}, {240, 432, 0, 0, 0x80FFFFFFu},
      {215, 395, 0, 0, 0x00FFFFFFu}, {251.5f, 366.25f, 0, 0, 0x40000000u}};
  const uint32_t fi[12] = {0, 1, 2, 0, 2, 3, 0, 3, 4, 0, 4, 5};
  BUI_raster_mesh(r, fan, 6, fi, 12, BUI_MESH_INDEX32, 0, NULL, 0, 0);
  /* clipped (scissor at fractional coordinates), the updated texture */
  const BuiMeshVertex q3[4] = {
      {320, 365, 0, 0, 0xFFFFFFFFu}, {400, 365, 1, 0, 0xFFFFFFFFu},
      {400, 435, 1, 1, 0xFFFFFFFFu}, {320, 435, 0, 1, 0xFFFFFFFFu}};
  const float clip[4] = {330.6f, 372.2f, 390.9f, 425.5f};
  BUI_raster_mesh(r, q3, 4, qi, 6, 0, tex2, clip, 0, 0);
  /* sub-pixel text-like quads sharing edges (no seams or double blending) */
  BuiMeshVertex strip[8];
  uint16_t si[18];
  for (int i = 0; i < 4; i++) {
    const float x = 410.3f + i * 15.25f;
    strip[2 * i] = (BuiMeshVertex){x, 370.6f, 0.1f * i, 0.2f, 0x9030A0FFu};
    strip[2 * i + 1] = (BuiMeshVertex){x, 430.4f, 0.1f * i, 0.9f, 0x9030A0FFu};
  }
  for (int i = 0; i < 3; i++) {
    const uint16_t a = (uint16_t)(2 * i);
    const uint16_t t6[6] = {a, (uint16_t)(a + 2), (uint16_t)(a + 3), a, (uint16_t)(a + 3),
                            (uint16_t)(a + 1)};
    memcpy(si + 6 * i, t6, sizeof(t6));
  }
  BUI_raster_mesh(r, strip, 8, si, 18, 0, tex, NULL, 0, 0);
}

static void scene(BuiRaster *r, int pass)
{
  BUI_raster_begin_frame(r, W, H);
  const float bg[4] = {0.16f, 0.16f, 0.17f, 1};
  BUI_raster_fill_rect(r, 0, 0, W, H, bg);
  const float red[4] = {0.9f, 0.2f, 0.2f, 1}, blue[4] = {0.2f, 0.4f, 0.9f, 0.6f};
  const float white[4] = {1, 1, 1, 1}, green[4] = {0.3f, 0.85f, 0.4f, 0.8f};
  BUI_raster_fill_rect(r, 10.25f, 10.5f, 60.5f, 20.75f, red);
  BUI_raster_frame_rect(r, 80, 10, 60, 30, 2, white);
  BUI_raster_round_rect(r, 150.5f, 10, 70, 30, 8, blue);
  BUI_raster_circle(r, 250, 25, 14, 0, green);
  BUI_raster_circle(r, 290, 25, 14, 2.5f, white);
  BUI_raster_ellipse(r, 340, 25, 30, 12, 0, red);
  BUI_raster_ellipse(r, 410, 25, 30, 12, 1.5f, white);
  BUI_raster_line(r, 10, 60, 120, 95, 1, white);
  BUI_raster_line(r, 10, 100, 120, 100, 2, green);
  BUI_raster_line(r, 130, 60, 140, 110, 3, red);
  const float tri[3][2] = {{160, 60}, {220, 110}, {150, 110}};
  const float tcol[3][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}};
  BUI_raster_triangles(r, tri, tcol, 3);
  const float star[5][2] = {{270, 55}, {290, 110}, {240, 75}, {300, 75}, {250, 110}};
  BUI_raster_polygon(r, star, 5, blue);
  const float in1[4] = {0.35f, 0.35f, 0.35f, 1}, in2[4] = {0.25f, 0.25f, 0.25f, 1};
  const float out[4] = {0.1f, 0.1f, 0.1f, 1}, emb[4] = {1, 1, 1, 0.1f};
  BUI_raster_widget(r, 320, 60, 120, 24, 5, BUI_CORNER_ALL, in1, in2, out, 1, emb);
  BUI_raster_widget(r, 320, 90, 120, 24, 5, BUI_CORNER_TOP_LEFT | BUI_CORNER_BOTTOM_RIGHT, in1,
                    NULL, out, 2, NULL);
  BuiWidgetBase wb;
  memset(&wb, 0, sizeof(wb));
  wb.rect[0] = 10;
  wb.rect[1] = 130;
  wb.rect[2] = 140;
  wb.rect[3] = 22;
  wb.rad = 4;
  wb.radi = 3;
  wb.corners = BUI_CORNER_ALL;
  memcpy(wb.inner1, in1, sizeof(in1));
  memcpy(wb.inner2, in2, sizeof(in2));
  memcpy(wb.outline, out, sizeof(out));
  memcpy(wb.emboss, emb, sizeof(emb));
  wb.pixelsize = 1;
  BUI_raster_widget_base(r, &wb);
  wb.rect[0] = 160;
  wb.shade_horizontal = 1;
  BUI_raster_widget_base(r, &wb);
  wb.rect[0] = 310;
  wb.shade_horizontal = 0;
  wb.alpha_checker = 1;
  wb.inner1[3] = wb.inner2[3] = 0.5f;
  BUI_raster_widget_base(r, &wb);
  BUI_raster_shadow(r, 30, 180, 120, 60, 6, 12, 0.5f);
  const float panel[4] = {0.3f, 0.3f, 0.32f, 1};
  BUI_raster_round_rect(r, 30, 180, 120, 60, 6, panel);
  const float c0[4] = {1, 0, 0, 1}, c1[4] = {0, 1, 0, 1}, c2[4] = {0, 0, 1, 1}, c3[4] = {1, 1, 0, 0.5f};
  BUI_raster_gradient(r, 170, 180, 100, 60, c0, c1, c2, c3);
  BUI_raster_hsv_circle(r, 320, 210, 30, 0.9f);
  const float light[3] = {-0.5f, 0.6f, 0.8f}, sph[4] = {0.6f, 0.4f, 0.2f, 1};
  BUI_raster_sphere(r, 400, 210, 30, light, sph);
  /* CSS box shadows: blurred and moved, a hard ring round an empty box, a blur wider than its box */
  const float sh_c[4] = {0.1f, 0.1f, 0.4f, 0.6f}, ring_c[4] = {0.9f, 0.2f, 0.2f, 1};
  const float sh_box[4] = {40, 380, 70, 40}, sh_shape[4] = {44, 390, 70, 40};
  BUI_raster_box_shadow(r, sh_shape, 10, 8, sh_c, sh_box, 10);
  const float ring_box[4] = {150, 380, 40, 40}, ring_shape[4] = {146, 376, 48, 48};
  BUI_raster_box_shadow(r, ring_shape, 24, 0, ring_c, ring_box, 20);
  const float dot_box[4] = {240, 395, 6, 6}, dot_shape[4] = {240, 399, 6, 6};
  BUI_raster_box_shadow(r, dot_shape, 3, 12, sh_c, dot_box, 3);
  uint32_t img[16 * 12];
  for (int i = 0; i < 16 * 12; i++) {
    img[i] = ((i % 16 + i / 16) & 1) ? 0xFFFF8000u : 0x80202080u;
  }
  const BuiPixmap pm = {img, 16, 12, 0}; /* premultiplied */
  BUI_raster_image(r, 20, 260, 64, 48, &pm, NULL, 0.9f, 0);
  const float part[4] = {4, 2, 8, 6};
  BUI_raster_image(r, 90, 330, 40, 30, &pm, part, 1.0f, BUI_IMAGE_NEAREST);
  BUI_raster_image(r, 140, 330, 16, 12, &pm, NULL, 1.0f, 0); /* 1:1 copy */
  /* clipped primitives */
  BUI_raster_set_clip(r, 100, 260, 120, 40);
  BUI_raster_round_rect(r, 90, 250, 80, 60, 10, red);
  BUI_raster_circle(r, 200, 280, 25, 0, green);
  BUI_raster_triangles(r, tri, tcol, 3);
  BUI_raster_set_clip(r, 0, 0, 0, 0);
  /* dot grids: apart, and overlapping (step under the diameter), cut by a clip */
  const float dots[4] = {0.8f, 0.8f, 0.9f, 0.7f};
  BUI_raster_dot_grid(r, 430.25f, 262.5f, 6.5f, 1.5f, 428, 260, 478, 300, dots);
  BUI_raster_set_clip(r, 430, 305, 40, 40);
  BUI_raster_dot_grid(r, 421.0f, 301.0f, 2.25f, 1.6f, 425, 300, 480, 350, dots);
  BUI_raster_set_clip(r, 0, 0, 0, 0);
  if (BUI_text_native()) {
    BUI_raster_set_font(r, "", 0);
    BUI_raster_text(r, 240, 300, "GPU parity: Hello", 17, 16, white);
    BUI_raster_set_font(r, "", BUI_FONT_BOLD);
    BUI_raster_text(r, 240, 330, "Bold text 123", 13, 20, green);
  }
  meshes(r);
  (void)pass;
  BUI_raster_end_frame(r);
}

static void ppm(const char *dir, const char *name, const uint32_t *px)
{
  char path[512];
  snprintf(path, sizeof(path), "%s/%s.ppm", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) {
    return;
  }
  fprintf(f, "P6\n%d %d\n255\n", W, H);
  for (int i = 0; i < W * H; i++) {
    const unsigned char c[3] = {(unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8),
                                (unsigned char)px[i]};
    fwrite(c, 1, 3, f);
  }
  fclose(f);
}

/* The largest difference of a color channel. */
static int pixel_diff(uint32_t a, uint32_t b)
{
  int d = 0;
  for (int s = 0; s < 24; s += 8) {
    const int da = abs((int)((a >> s) & 0xFF) - (int)((b >> s) & 0xFF));
    d = da > d ? da : d;
  }
  return d;
}

/* Compares one GPU frame against the CPU frame. `text_tol`: Slug computes
 * glyph coverage analytically instead of from stb's bitmaps, so text edges
 * may differ by a few levels of AA; only gross differences count there. */
static int compare(const uint32_t *a, const uint32_t *b, const char *label, int slug)
{
  int bad = 0, gross = 0, maxd = 0, mesh_bad = 0, mesh_max = 0;
  static uint32_t diff[W * H];
  for (int i = 0; i < W * H; i++) {
    const int d = pixel_diff(a[i], b[i]);
    maxd = d > maxd ? d : maxd;
    bad += d > 3;
    gross += d > 64;
    if (i / W >= 360) { /* the textured meshes */
      mesh_bad += d > 3;
      mesh_max = d > mesh_max ? d : mesh_max;
    }
    const unsigned v = d > 255 / 8 ? 255u : (unsigned)d * 8u;
    diff[i] = (v << 16) | (v << 8) | v;
  }
  const char *dir = getenv("BUI_PARITY_PPM");
  if (dir) {
    char name[64];
    snprintf(name, sizeof(name), "parity_gpu_%s", label);
    ppm(dir, name, b);
    snprintf(name, sizeof(name), "parity_diff_%s", label);
    ppm(dir, name, diff);
  }
  printf("gpu parity (%s): %d of %d pixels differ by more than 3, %d by more than 64 (max %d)\n",
         label, bad, W * H, gross, maxd);
  printf("gpu parity (%s): meshes: %d pixels differ by more than 3 (max %d)\n", label, mesh_bad,
         mesh_max);
  if (mesh_bad > W * 80 / 200) { /* > 0.5% of the mesh band */
    return 0;
  }
  if (slug) {
    return bad < W * H / 100 && gross < W * H / 2000; /* AA differences on text only */
  }
  return bad <= W * H / 500; /* < 0.2% (edge rounding) */
}

/* BUI_gpu_slug() reads BUI_SLUG once and caches it, so setting the variable
 * here would leave every pass on its first value: switch it directly. */
static void set_slug(int on)
{
  BUI_gpu_set_slug(on);
}

/* Meshes drawn through raster views over horizontal bands (what parallel
 * band drawing does) must give exactly the pixels of one serial draw. */
static int mesh_bands(void)
{
  const float bg[4] = {0.16f, 0.16f, 0.17f, 1};
  BuiRaster *serial = BUI_raster_create(W, H), *banded = BUI_raster_create(W, H);
  BUI_raster_begin_frame(serial, W, H);
  BUI_raster_fill_rect(serial, 0, 0, W, H, bg);
  meshes(serial);
  BUI_raster_end_frame(serial);
  BUI_raster_begin_frame(banded, W, H);
  BUI_raster_fill_rect(banded, 0, 0, W, H, bg);
  BuiRaster *view = (BuiRaster *)malloc(BUI_raster_view_size());
  for (int y = 0; y < H; y += 7) { /* odd band height: bands split triangles anywhere */
    BUI_raster_view(banded, view, 0, y, W, y + 7);
    meshes(view);
  }
  free(view);
  BUI_raster_end_frame(banded);
  const int same = memcmp(BUI_raster_pixels(serial), BUI_raster_pixels(banded),
                          sizeof(uint32_t) * W * H) == 0;
  printf("mesh bands: %s\n", same ? "identical to serial drawing" : "DIFFER from serial drawing");
  BUI_raster_free(serial);
  BUI_raster_free(banded);
  return same;
}

/* Dot grids on the CPU raster and the GPU: a dot over the pixel must show even when the grid
 * shader would visit too few dots per axis to find it, and dots whose index is past 2^24 (where a
 * float index stops advancing) must be drawn, once each. */
static int dot_grids(void)
{
  const float bg[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
  int ok = 1;
  for (int k = 0; k < 2; k++) {
    BuiRaster *r = BUI_raster_create(65, 65);
    if (k == 1 && !test_gpu_attach(r)) {
      printf("dot grids: no GPU device, skipped\n");
      BUI_raster_free(r);
      break;
    }
    BUI_raster_begin_frame(r, 65, 65);
    BUI_raster_fill_rect(r, 0, 0, 65, 65, bg);
    BUI_raster_dot_grid(r, 0.5f, 0.5f, 1.0f, 32.0f, 0, 0, 65, 65, white);
    BUI_raster_end_frame(r);
    const uint32_t wide = BUI_raster_pixels(r)[32 * 65 + 32] & 0xFFFFFFu;
    BUI_raster_begin_frame(r, 65, 65);
    BUI_raster_fill_rect(r, 0, 0, 65, 65, bg);
    BUI_raster_dot_grid(r, -16777216.0f, 0.5f, 1.0f, 1.0f, 0, 0, 10, 10, white);
    BUI_raster_end_frame(r);
    const uint32_t far_in = BUI_raster_pixels(r)[5 * 65 + 5] & 0xFFFFFFu;
    const uint32_t far_out = BUI_raster_pixels(r)[5 * 65 + 20] & 0xFFFFFFu;
    /* bounds far outside the frame change nothing */
    uint32_t phase[2][4];
    for (int b = 0; b < 2; b++) {
      BUI_raster_begin_frame(r, 65, 65);
      BUI_raster_fill_rect(r, 0, 0, 65, 65, bg);
      BUI_raster_dot_grid(r, 0.25f, 0.5f, 1.0f, 0.5f, b ? -16777216.0f : 0.0f, 0, 10, 1, white);
      BUI_raster_end_frame(r);
      for (int x = 0; x < 4; x++) { /* past x = 0, which a dot left of the near bounds touches */
        phase[b][x] = BUI_raster_pixels(r)[x + 1];
      }
    }
    const int same = memcmp(phase[0], phase[1], sizeof(phase[0])) == 0 && wide == 0xFFFFFFu && far_in == 0xFFFFFFu && far_out == 0;
    printf("dot grids (%s): %06x %06x %06x: %s\n", k ? "GPU" : "CPU", (unsigned)wide,
           (unsigned)far_in, (unsigned)far_out, same ? "ok" : "WRONG");
    ok &= same;
    BUI_raster_free(r);
  }
  return ok;
}

/* A transparent window's region, cleared, drawn after one that ended with an image of its own
 * texture: its atlas image must not sample that texture. */
static int image_after_clear(void)
{
  enum { IW = 64, IH = 32, BIG = 2100 };
  static uint32_t red[16 * 16], blue[BIG * 4];
  for (int i = 0; i < 16 * 16; i++) {
    red[i] = 0xFFFF0000u;
  }
  for (int i = 0; i < BIG * 4; i++) {
    blue[i] = 0xFF0000FFu;
  }
  const BuiPixmap small = {red, 16, 16, 501}, big = {blue, BIG, 4, 502};
  BuiRaster *r = BUI_raster_create(IW, IH);
  BUI_raster_set_alpha(r, 1);
  if (!test_gpu_attach(r)) {
    printf("image after clear: no GPU device, skipped\n");
    BUI_raster_free(r);
    return 1;
  }
  for (int frame = 0; frame < 2; frame++) { /* the first uploads both images */
    BUI_raster_begin_frame(r, IW, IH);
    BUI_raster_clear(r, 0, 0, 32, IH);
    BUI_raster_image(r, 0, 0, 32, IH, &big, NULL, 1.0f, 0);
    BUI_raster_clear(r, 32, 0, 32, IH);
    BUI_raster_image(r, 32, 0, 32, IH, &small, NULL, 1.0f, 0);
    BUI_raster_end_frame(r);
  }
  const uint32_t *px = BUI_raster_pixels(r);
  const uint32_t a = px[16 * IW + 16], b = px[16 * IW + 48];
  const int ok = a == 0xFF0000FFu && b == 0xFFFF0000u;
  printf("image after clear: %08x %08x: %s\n", (unsigned)a, (unsigned)b, ok ? "ok" : "WRONG");
  BUI_raster_free(r);
  return ok;
}

/* Images over the atlas (2047 px) take a texture of their own on the GPU;
 * past the device limit they are tiled (forced here with a small limit). */
#define BW 2600
#define BH 300
static int big_image(int max_texture)
{
  static uint32_t px[BW * BH];
  for (int y = 0; y < BH; y++) {
    for (int x = 0; x < BW; x++) {
      const uint32_t a = (x / 40 + y / 40) & 1 ? 255u : 160u; /* premultiplied */
      const uint32_t r = (uint32_t)(x * 255 / BW) * a / 255, g = (uint32_t)(y * 255 / BH) * a / 255;
      px[y * BW + x] = a << 24 | r << 16 | g << 8 | ((x ^ y) & 0x3F) * a / 255;
    }
  }
  const BuiPixmap pm = {px, BW, BH, 77};
  const float part[4] = {1150.5f, 40.25f, 300, 80};
  BuiRaster *rs[2] = {BUI_raster_create(640, 200), BUI_raster_create(640, 200)};
  if (max_texture) {
    char v[32];
    snprintf(v, sizeof(v), "%d", max_texture);
#ifdef _WIN32
    _putenv_s("BUI_GPU_MAX_TEXTURE", v);
#else
    setenv("BUI_GPU_MAX_TEXTURE", v, 1);
#endif
  }
  int ok = 1;
  if (!test_gpu_attach(rs[1])) {
    printf("big images: no GPU device, skipped\n");
  }
  else {
    for (int k = 0; k < 2; k++) {
      const float bg[4] = {0.16f, 0.16f, 0.17f, 1};
      BUI_raster_begin_frame(rs[k], 640, 200);
      BUI_raster_fill_rect(rs[k], 0, 0, 640, 200, bg);
      BUI_raster_image(rs[k], 10, 10, 600, 69, &pm, NULL, 1.0f, 0);       /* downscaled */
      BUI_raster_image(rs[k], 20, 90, 450, 100, &pm, part, 0.8f, 0);      /* crop, upscaled */
      BUI_raster_image(rs[k], 480, 90, 150, 100, &pm, part, 1.0f, BUI_IMAGE_NEAREST);
      BUI_raster_end_frame(rs[k]);
    }
    const uint32_t *a = BUI_raster_pixels(rs[0]), *b = BUI_raster_pixels(rs[1]);
    int bad = 0, maxd = 0;
    for (int i = 0; i < 640 * 200; i++) {
      const int d = pixel_diff(a[i], b[i]);
      maxd = d > maxd ? d : maxd;
      bad += d > 3;
    }
    ok = bad <= 640 * 200 / 500;
    printf("big images (%s): %d of %d pixels differ by more than 3 (max %d)\n",
           max_texture ? "tiled" : "own texture", bad, 640 * 200, maxd);
  }
  BUI_raster_free(rs[0]);
  BUI_raster_free(rs[1]);
  return ok;
}

/* Video frames (NV12): converted on the CPU while drawing, in the shader on
 * the GPU. Two frames of one stream: the second updates the first's texture
 * in place, and must show (not the stale first frame). */
#define VW 320
#define VH 180
static void nv12_frame(uint8_t *f, int t)
{
  uint8_t *uv = f + VW * VH;
  for (int y = 0; y < VH; y++) {
    for (int x = 0; x < VW; x++) {
      f[y * VW + x] = (uint8_t)(16 + ((x * 219 / VW + t * 40) % 220));
    }
  }
  for (int y = 0; y < VH / 2; y++) {
    for (int x = 0; x < VW / 2; x++) {
      uv[y * VW + x * 2] = (uint8_t)(16 + (x * 224 / (VW / 2)));
      uv[y * VW + x * 2 + 1] = (uint8_t)(16 + ((y * 2 + t * 30) % 224));
    }
  }
}

/* Unscaled video whose chroma changes at every pair: no blending between pairs, as on the CPU. */
static int video_chroma_edges(void)
{
  enum { N = 32 };
  static uint8_t f[N * N * 3 / 2];
  memset(f, 128, N * N);
  for (int y = 0; y < N / 2; y++) {
    for (int x = 0; x < N / 2; x++) {
      memset(f + N * N + y * N + x * 2, (x + y) & 1 ? 192 : 64, 2);
    }
  }
  const BuiPixmap pm = {(const uint32_t *)f, N, N, 980, BUI_PIXMAP_NV12_BT709, 4545};
  const float part[4] = {3, 5, 20, 20}; /* odd: starts inside a pair */
  BuiRaster *rs[2] = {BUI_raster_create(2 * N, N), BUI_raster_create(2 * N, N)};
  int bad = 0, maxd = 0;
  if (!test_gpu_attach(rs[1])) {
    printf("video chroma edges: no GPU device, skipped\n");
  }
  else {
    for (int k = 0; k < 2; k++) {
      BUI_raster_begin_frame(rs[k], 2 * N, N);
      BUI_raster_image(rs[k], 0, 0, N, N, &pm, NULL, 1.0f, 0);
      BUI_raster_image(rs[k], N + 1, 2, 20, 20, &pm, part, 1.0f, 0);
      BUI_raster_end_frame(rs[k]);
    }
    const uint32_t *a = BUI_raster_pixels(rs[0]), *b = BUI_raster_pixels(rs[1]);
    for (int i = 0; i < 2 * N * N; i++) {
      const int d = pixel_diff(a[i], b[i]);
      maxd = d > maxd ? d : maxd;
      bad += d > 3;
    }
    printf("video chroma edges: %d of %d pixels differ by more than 3 (max %d)\n", bad, 2 * N * N,
           maxd);
  }
  BUI_image_forget(4545);
  BUI_raster_free(rs[0]);
  BUI_raster_free(rs[1]);
  return bad == 0;
}

/* Two frames of one stream in one frame: each draw must show its own. */
static int video_two_frames(void)
{
  enum { N = 32 };
  static uint8_t f[2][N * N * 3 / 2];
  for (int k = 0; k < 2; k++) {
    memset(f[k], k ? 220 : 40, N * N);
    memset(f[k] + N * N, 128, N * N / 2);
  }
  BuiRaster *r = BUI_raster_create(2 * N, N);
  if (!test_gpu_attach(r)) {
    printf("two video frames: no GPU device, skipped\n");
    BUI_raster_free(r);
    return 1;
  }
  const BuiPixmap first = {(const uint32_t *)f[0], N, N, 970, BUI_PIXMAP_NV12_BT709, 4444};
  const BuiPixmap second = {(const uint32_t *)f[1], N, N, 971, BUI_PIXMAP_NV12_BT709, 4444};
  BUI_raster_begin_frame(r, 2 * N, N);
  BUI_raster_image(r, 0, 0, N, N, &first, NULL, 1.0f, 0);
  BUI_raster_image(r, N, 0, N, N, &second, NULL, 1.0f, 0);
  BUI_raster_end_frame(r);
  const uint32_t *px = BUI_raster_pixels(r);
  const unsigned a = px[N / 2 * 2 * N + N / 2] & 0xFF, b = px[N / 2 * 2 * N + N + N / 2] & 0xFF;
  const int ok = a < 60 && b > 200;
  printf("two video frames: %u %u: %s\n", a, b, ok ? "ok" : "WRONG");
  BUI_image_forget(4444);
  BUI_raster_free(r);
  return ok;
}

#ifdef __APPLE__
/* More attached rasters than a Metal queue has command buffers (64), none of them drawn. */
static int idle_rasters(void)
{
  enum { N = 66 };
  BuiRaster *rs[N];
  int n = 0;
  for (; n < N; n++) {
    rs[n] = BUI_raster_create(16, 16);
    if (!test_gpu_attach(rs[n])) {
      n++;
      break;
    }
  }
  printf("idle rasters: %d attached\n", n);
  for (int i = 0; i < n; i++) {
    BUI_raster_free(rs[i]);
  }
  return 1;
}
#endif

static int video_frames(void)
{
  static uint8_t f[2][VW * VH * 3 / 2];
  nv12_frame(f[0], 0);
  nv12_frame(f[1], 1);
  BuiRaster *rs[2] = {BUI_raster_create(640, 200), BUI_raster_create(640, 200)};
  int ok = 1;
  if (!test_gpu_attach(rs[1])) {
    printf("video frames: no GPU device, skipped\n");
  }
  else {
    const float part[4] = {40.5f, 20.25f, 200, 120};
    for (int frame = 0; frame < 2; frame++) {
      const BuiPixmap pm = {(const uint32_t *)f[frame], VW, VH, 900 + (uint64_t)frame,
                            BUI_PIXMAP_NV12_BT709, 4242};
      const BuiPixmap sd = {(const uint32_t *)f[frame], VW, VH, 950 + (uint64_t)frame,
                            BUI_PIXMAP_NV12_BT601, 4343};
      for (int k = 0; k < 2; k++) {
        const float bg[4] = {0.16f, 0.16f, 0.17f, 1};
        BUI_raster_begin_frame(rs[k], 640, 200);
        BUI_raster_fill_rect(rs[k], 0, 0, 640, 200, bg);
        BUI_raster_image(rs[k], 0, 0, VW, VH, &pm, NULL, 1.0f, 0);            /* 1:1 */
        BUI_raster_image(rs[k], 330, 10, 150, 84, &pm, NULL, 1.0f, 0);        /* down */
        BUI_raster_image(rs[k], 330, 100, 200, 96, &sd, part, 0.7f, 0);       /* crop, up, BT.601 */
        BUI_raster_image(rs[k], 540, 10, 90, 60, &sd, part, 1.0f, BUI_IMAGE_NEAREST);
        BUI_raster_end_frame(rs[k]);
      }
      const uint32_t *a = BUI_raster_pixels(rs[0]), *b = BUI_raster_pixels(rs[1]);
      int bad = 0, maxd = 0;
      for (int i = 0; i < 640 * 200; i++) {
        const int d = pixel_diff(a[i], b[i]);
        maxd = d > maxd ? d : maxd;
        bad += d > 3;
      }
      ok &= bad <= 640 * 200 / 500;
      printf("video frame %d (NV12): %d of %d pixels differ by more than 3 (max %d)\n", frame, bad,
             640 * 200, maxd);
    }
  }
  BUI_image_forget(4242);
  BUI_image_forget(4343);
  BUI_raster_free(rs[0]);
  BUI_raster_free(rs[1]);
  return ok;
}

/* Text under 40 px comes from the glyph atlas by default, which has upright bitmaps only: synthetic
 * italic (the default font has no italic) must stay on Slug, or it renders upright. The mode is the
 * default here (nothing chose one yet): the GPU's italic must match the CPU's slant, not the
 * upright text. */
static int italic_default(void)
{
  enum { IW = 220, IH = 40 };
  static uint32_t px[3][IW * IH];
  const float white[4] = {1, 1, 1, 1};
  for (int k = 0; k < 3; k++) { /* 0: CPU italic, 1: GPU italic, 2: CPU upright */
    BuiRaster *r = BUI_raster_create(IW, IH);
    if (k == 1 && !test_gpu_attach(r)) {
      printf("gpu parity: no GPU device, italic skipped\n");
      BUI_raster_free(r);
      return 1;
    }
    BUI_raster_begin_frame(r, IW, IH);
    const float bg[4] = {0, 0, 0, 1};
    BUI_raster_fill_rect(r, 0, 0, IW, IH, bg);
    BUI_raster_set_font(r, "", k == 2 ? 0 : BUI_FONT_ITALIC);
    BUI_raster_text(r, 8, 26, "Italic WAVE fjord", 16, 16, white);
    BUI_raster_end_frame(r);
    memcpy(px[k], BUI_raster_pixels(r), sizeof(px[k]));
    BUI_raster_free(r);
  }
  int ink = 0, gpu_off = 0, upright_off = 0;
  for (int i = 0; i < IW * IH; i++) {
    const int c = (int)(px[0][i] & 255), g = (int)(px[1][i] & 255), u = (int)(px[2][i] & 255);
    ink += c > 64;
    gpu_off += abs(c - g) > 96;
    upright_off += abs(c - u) > 96;
  }
  const int ok = ink > 100 && upright_off > ink / 4 && gpu_off * 3 < upright_off;
  printf("italic text (default mode): %d ink pixels; the GPU differs from the CPU's italic in %d, upright "
         "would in %d: %s\n", ink, gpu_off, upright_off, ok ? "ok" : "FAILED");
  return ok;
}

int main(void)
{
  BuiRaster *cpu = BUI_raster_create(W, H);
  scene(cpu, 0);
  const uint32_t *a = BUI_raster_pixels(cpu);
  if (getenv("BUI_PARITY_PPM")) {
    ppm(getenv("BUI_PARITY_PPM"), "parity_cpu", a);
  }
  int ok = mesh_bands();
  ok &= italic_default(); /* before anything chooses a text mode */
  /* text from glyph bitmaps (exact), then from glyph outlines (Slug) */
  for (int slug = 0; slug < 2; slug++) {
    set_slug(slug);
    BuiRaster *gpu = BUI_raster_create(W, H);
    if (!test_gpu_attach(gpu)) {
      printf("gpu parity: no GPU device, skipped\n");
      BUI_raster_free(gpu);
      break;
    }
    scene(gpu, 1);
    static uint32_t b[W * H];
    memcpy(b, BUI_raster_pixels(gpu), sizeof(b));
    ok &= compare(a, b, slug ? "slug" : "atlas", slug);
    BUI_raster_free(gpu);
  }
  BUI_raster_free(cpu);
  ok &= dot_grids();
  ok &= image_after_clear();
  ok &= big_image(0);
  ok &= video_frames();
  ok &= video_chroma_edges();
  ok &= video_two_frames();
#ifdef __APPLE__
  ok &= idle_rasters(); /* hangs where one fails */
#endif
  ok &= big_image(512); /* tiles of 510 px with a pixel of overlap */
  return ok ? 0 : 1;
}
