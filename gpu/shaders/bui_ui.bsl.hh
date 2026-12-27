/* BUI GPU renderer shaders: the one source every GPU backend compiles.
 *
 * One instanced quad per primitive, like Blender's GPU_SHADER_2D_WIDGET_BASE_INST batches
 * (interface_widgets.cc): the CPU appends 128-byte instances (BuiGpuInst) and every run of them is
 * a single instanced draw. The pixel shader evaluates the same coverage formulas as the software
 * raster (gpu_raster.c), so both renderers produce the same image. Output is premultiplied (blend
 * ONE, ONE_MINUS_SRC_ALPHA); layers inside one primitive (emboss, fill, outline) are composited
 * here, in the order the software raster blends them.
 *
 * Written in Blender's shader syntax (the .bsl.hh files of its gpu/shaders) and translated by
 * gpu/shader_tool: to MSL at build time (Metal compiles it at run time) and to HLSL by
 * gpu/shaders/build.sh (the Direct3D bytecode in gpu_d3d11_shaders.h). Vertex attributes are bound
 * by [[attribute(n)]] (Metal) and by their member name, upper-cased, as the semantic (gpu_dx.c's
 * input layouts). Textures are fragment-stage resources.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

namespace bui::ui {

/* instance kinds: keep in sync with BG_* in gpu/intern/gpu_d3d11.h */
static constexpr int K_RECT = 0;
static constexpr int K_WIDGET = 1;
static constexpr int K_ELLIPSE = 2;
static constexpr int K_LINE = 3;
static constexpr int K_MASK = 4;
static constexpr int K_IMAGE = 5;
static constexpr int K_SHADOW = 6;
static constexpr int K_GRADIENT = 7;
static constexpr int K_HSV = 8;
static constexpr int K_SPHERE = 9;
static constexpr int K_SLUG = 10;
static constexpr int K_DOTGRID = 11;

static constexpr uint W_SHADE_H = 1u;
static constexpr uint W_CHECKER = 2u;
static constexpr uint W_LEGACY = 4u;
static constexpr uint W_INNER = 8u;

struct [[host_shared]] Frame {
  float2 to_ndc; /* 2 / target size */
  float2 _pad;
};

/* -------------------------------------------------------------------- */
/** \name Stage interfaces
 * \{ */

/* BuiGpuInst: per instance */
struct Inst {
  [[attribute(0)]] float4 rect;
  [[attribute(1)]] float4 bounds; /* pixel box x0, y0, x1, y1, already clipped */
  [[attribute(2)]] float4 color0;
  [[attribute(3)]] float4 color1;
  [[attribute(4)]] float4 color2;
  [[attribute(5)]] float4 color3;
  [[attribute(6)]] float4 params; /* x = kind */
  [[attribute(7)]] float4 extra;
};

struct QuadOut {
  [[flat]] float4 rect;
  [[flat]] float4 c0;
  [[flat]] float4 c1;
  [[flat]] float4 c2;
  [[flat]] float4 c3;
  [[flat]] float4 p;
  [[flat]] float4 uv;
};

/* BuiGpuTriV: per-vertex colored triangles (the BuiGpuSink seam), clipped per vertex */
struct TriIn {
  [[attribute(0)]] float2 position;
  [[attribute(1)]] float4 color;
  [[attribute(2)]] float4 clip;
};

struct TriOut {
  [[smooth]] float4 color;
  [[flat]] float4 clip;
};

/* BuiMeshVertex (= ImDrawVert): position, texture coordinates, RGBA8 color (straight alpha) */
struct MeshIn {
  [[attribute(0)]] float2 position;
  [[attribute(1)]] float2 texcoord;
  [[attribute(2)]] float4 color;
};

struct MeshOut {
  [[smooth]] float2 uv;
  [[smooth]] float4 color;
};

struct FragOut {
  [[frag_color(0)]] float4 color;
};

/** \} */

/* Rounded box with a per-corner radius mask (gpu_raster.c sd_widget_box). */
float sd_box(float2 s, float2 c, float2 hb, float rad, uint corners)
{
  const float2 p = s - c;
  const uint bit = p.y < 0.0f ? (p.x < 0.0f ? 1u : 2u) : (p.x < 0.0f ? 8u : 4u);
  const float r = (corners & bit) != 0u ? rad : 0.0f;
  const float2 q = abs(p) - (hb - r);
  if (q.x <= 0.0f || q.y <= 0.0f) {
    return max(q.x, q.y) - r;
  }
  return length(q) - r;
}

/* erf, to 5e-4 (Abramowitz & Stegun 7.1.27). */
float2 erf2(float2 x)
{
  const float2 sg = sign(x), a = abs(x);
  float2 t = 1.0f + (0.278393f + (0.230389f + 0.078108f * (a * a)) * a) * a;
  t *= t;
  return sg - sg / (t * t);
}

/* A rounded box (half size hb, corner `corner`) blurred by a Gaussian of `sigma`, at p from its
 * centre: exact along x, four samples along y (Evan Wallace). gpu_raster.c shadow_gauss. */
float shadow_gauss(float2 p, float2 hb, float corner, float sigma)
{
  const float lo = p.y - hb.y, hi = p.y + hb.y;
  const float start = clamp(-3.0f * sigma, lo, hi), end = clamp(3.0f * sigma, lo, hi);
  const float dy = (end - start) * 0.25f, k = 0.70710678f / sigma;
  const float norm = dy / (2.50662827f * sigma);
  float y = start + dy * 0.5f, v = 0.0f;
  for (int i = 0; i < 4; i++) {
    const float delta = min(hb.y - corner - abs(p.y - y), 0.0f);
    const float curved = hb.x - corner + sqrt(max(0.0f, corner * corner - delta * delta));
    const float2 e = erf2((p.x + float2(curved, -curved)) * k);
    v += 0.5f * (e.x - e.y) * exp(-(y * y) / (2.0f * sigma * sigma)) * norm;
    y += dy;
  }
  return v;
}

/* Source-over of a straight color into a premultiplied accumulator. */
float4 over(float4 acc, float4 c, float cov)
{
  const float a = saturate(c.a * cov);
  return float4(c.rgb * a + acc.rgb * (1.0f - a), a + acc.a * (1.0f - a));
}

float4 premul(float4 c, float cov)
{
  const float a = saturate(c.a * cov);
  return float4(c.rgb * a, a);
}

float3 hsv_to_rgb(float h, float s, float v)
{
  h = h - floor(h);
  const float h6 = h * 6.0f;
  const float3 rgb = saturate(
      float3(abs(h6 - 3.0f) - 1.0f, 2.0f - abs(h6 - 2.0f), 2.0f - abs(h6 - 4.0f)));
  return ((rgb - 1.0f) * s + 1.0f) * v;
}

/* -------------------------------------------------------------------- */
/** \name Slug glyph coverage
 *
 * Ported from Eric Lengyel's reference shaders (https://github.com/EricLengyel/Slug, MIT
 * license): "Slug shader code Copyright 2017 by Eric Lengyel." Coordinates are font units
 * (y up); data is addressed linearly over 4096-wide textures and read with texelFetch, never
 * sampled (RGBA32F is not filterable everywhere).
 * \{ */

int2 slug_loc(uint i)
{
  return int2(int(i & 4095u), int(i >> 12));
}

uint slug_root_code(float y1, float y2, float y3)
{
  const uint i1 = floatBitsToUint(y1) >> 31u;
  const uint i2 = floatBitsToUint(y2) >> 30u;
  const uint i3 = floatBitsToUint(y3) >> 29u;
  uint shift = (i2 & 2u) | (i1 & ~2u);
  shift = (i3 & 4u) | (shift & ~4u);
  return (0x2E74u >> shift) & 0x0101u;
}

float2 slug_solve_h(float4 p12, float2 p3)
{
  const float2 a = p12.xy - p12.zw * 2.0f + p3;
  const float2 b = p12.xy - p12.zw;
  const float ra = 1.0f / a.y, rb = 0.5f / b.y;
  const float d = sqrt(max(b.y * b.y - a.y * p12.y, 0.0f));
  float t1 = (b.y - d) * ra, t2 = (b.y + d) * ra;
  if (abs(a.y) < 1.0f / 65536.0f) {
    t1 = t2 = p12.y * rb;
  }
  return float2((a.x * t1 - b.x * 2.0f) * t1 + p12.x, (a.x * t2 - b.x * 2.0f) * t2 + p12.x);
}

float2 slug_solve_v(float4 p12, float2 p3)
{
  const float2 a = p12.xy - p12.zw * 2.0f + p3;
  const float2 b = p12.xy - p12.zw;
  const float ra = 1.0f / a.x, rb = 0.5f / b.x;
  const float d = sqrt(max(b.x * b.x - a.x * p12.x, 0.0f));
  float t1 = (b.x - d) * ra, t2 = (b.x + d) * ra;
  if (abs(a.x) < 1.0f / 65536.0f) {
    t1 = t2 = p12.x * rb;
  }
  return float2((a.y * t1 - b.y * 2.0f) * t1 + p12.y, (a.y * t2 - b.y * 2.0f) * t2 + p12.y);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Instance shapes
 * \{ */

/* Same coverage as gpu_raster.c's widget base (sd_widget_box), which interface_widgets.cc's
 * GPU_SHADER_2D_WIDGET_BASE_INST (gpu_shader_widget_base.bsl.hh) draws in Blender: emboss under
 * the bottom half, the inner fill (shaded or checkered), the outline band. */
float4 widget(QuadOut v, float2 s)
{
  const float4 R = v.rect;
  const float x = R.x, y = R.y, w = R.z, h = R.w;
  const float2 hb = float2(w, h) * 0.5f, c = R.xy + hb;
  const float rad = v.p.y, radi = v.p.z, px1 = v.p.w;
  const uint corners = uint(v.uv.x), flags = uint(v.uv.y);
  const float ow = v.uv.z;
  float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);
  const float d = sd_box(s, c, hb, rad, corners);
  const float co = saturate(0.5f - d);
  if (v.c3.a > 0.0f && s.y > c.y) {
    const float de = sd_box(s - float2(0.0f, px1), c, hb, rad, corners);
    const float ec = saturate(0.5f - de) - co;
    if (ec > 0.0f) {
      acc = over(acc, v.c3, ec);
    }
  }
  if (co > 0.0f) {
    float ci, band, t;
    if ((flags & W_LEGACY) != 0u) {
      ci = co;
      band = ow > 0.0f ? co - saturate(0.5f - (d + ow)) : 0.0f;
      t = saturate((s.y - y) / h);
    }
    else {
      const float di = sd_box(s, c, hb - px1, radi, corners);
      ci = min(co, saturate(0.5f - di));
      band = co - ci;
      t = (flags & W_SHADE_H) != 0u ? saturate((s.x - (x + px1)) / max(1.0f, w - 2.0f * px1)) :
                                      saturate((s.y - (y + px1)) / max(1.0f, h - 2.0f * px1));
    }
    if ((flags & W_INNER) != 0u && ci > 0.0f) {
      if ((flags & W_CHECKER) != 0u) {
        const int cell = (int((s.x - x) / 8.0f) + int((s.y - y) / 8.0f)) & 1;
        const float g = cell != 0 ? 160.0f / 255.0f : 100.0f / 255.0f;
        acc = over(acc, float4(g, g, g, 1.0f), ci);
      }
      acc = over(acc, mix(v.c0, v.c1, t), ci);
    }
    if (v.c2.a > 0.0f && band > 0.0f) {
      acc = over(acc, v.c2, band);
    }
  }
  return acc;
}

/* gpu_raster.c shadow_keep: the shape R (corner p.y) faded out (uv.y 0: a menu's smoothstep
 * over p.z; 1: a Gaussian of sigma p.z), in c0 times p.w, only outside the box c1 (corner
 * uv.x). */
float4 shadow(QuadOut v, float2 s)
{
  const float4 R = v.rect;
  const float rad = v.p.y, size = v.p.z, gain = v.p.w;
  const float2 hb = R.zw * 0.5f;
  const float2 c = R.xy + hb;
  const float2 bhb = v.c1.zw * 0.5f;
  const float dbox = sd_box(s, v.c1.xy + bhb, bhb, v.uv.x, 15u);
  if (dbox <= -0.5f) {
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
  }
  float t;
  if (v.uv.y < 0.5f) {
    const float d = sd_box(s, c, hb, rad, 15u);
    if (d >= size) {
      return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    t = 1.0f - saturate(d / size);
    t = t * t * (3.0f - 2.0f * t);
  }
  else if (size < 0.25f) {
    t = saturate(0.5f - sd_box(s, c, hb, rad, 15u));
  }
  else {
    t = shadow_gauss(s - c, hb, rad, size);
  }
  return premul(v.c0, t * gain * saturate(0.5f + dbox));
}

/* BUI_raster_dot_grid: discs of radius rect.w at rect.xy + (i, j) * rect.z, i in [uv.x, uv.z),
 * j in [uv.y, uv.w), each covering as K_ELLIPSE's circle. Dots of one colour composite in any
 * order to 1 - prod(1 - a), so only those within reach of the pixel are visited: at most
 * BUI_DOT_GRID_REACH (gpu_raster.c, which draws wider dots one by one) per axis. */
float4 dot_grid(QuadOut v, float2 s)
{
  const float4 R = v.rect;
  const float reach = R.w + 0.5f;
  const float2 lo = max(ceil((s - reach - R.xy) / R.z), v.uv.xy);
  const float2 hi = min(floor((s + reach - R.xy) / R.z), v.uv.zw - 1.0f);
  float keep = 1.0f;
  for (int j = 0; j < 8 && lo.y + float(j) <= hi.y; j++) {
    for (int i = 0; i < 8 && lo.x + float(i) <= hi.x; i++) {
      const float2 c = R.xy + float2(lo.x + float(i), lo.y + float(j)) * R.z;
      keep *= 1.0f - saturate(v.c0.a * saturate(R.w - length(s - c) + 0.5f));
    }
  }
  return float4(v.c0.rgb * (1.0f - keep), 1.0f - keep);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Resources
 * \{ */

struct Resources {
  [[uniform(0)]] const Frame frame;
  [[sampler(0)]] sampler2D mask_tex;   /* text masks (R8) */
  [[sampler(1)]] sampler2D rgba_tex;   /* the image atlas or a big image (BGRA8); NV12 luma (R8) */
  [[sampler(2)]] sampler2D curve_tex;  /* Slug: (p1, p2), (p3, -) per curve (RGBA32F) */
  [[sampler(3)]] usampler2D band_tex;  /* Slug: band headers (count, at), entries (RG32UI) */
  [[sampler(4)]] sampler2D mesh_tex;   /* a mesh's texture (RGBA8) */
  [[sampler(5)]] sampler2D uv_tex;     /* NV12 chroma (RG8) */

  float4 to_clip(float2 xy) const
  {
    return float4(xy.x * frame.to_ndc.x - 1.0f, 1.0f - xy.y * frame.to_ndc.y, 0.0f, 1.0f);
  }

  /* rc: sample position (font units); ppu: pixels per font unit;
   * bt: band transform (y scale, y offset, x scale, x offset);
   * at: first band header; nh, nv: band counts. */
  float slug_coverage(float2 rc, float ppu, float4 bt, uint at, int nh, int nv) const
  {
    const int2 bi = clamp(int2(int(rc.y * bt.x + bt.y), int(rc.x * bt.z + bt.w)),
                          int2(0, 0),
                          int2(nh - 1, nv - 1));

    float xcov = 0.0f, xwgt = 0.0f;
    const uint2 hb = texelFetch(band_tex, slug_loc(at + uint(bi.x)), 0).xy;
    for (uint i = 0u; i < hb.x; i++) {
      const int2 cl = slug_loc(texelFetch(band_tex, slug_loc(hb.y + i), 0).x);
      const float4 p12 = texelFetch(curve_tex, cl, 0) - rc.xyxy;
      const float2 p3 = texelFetch(curve_tex, int2(cl.x + 1, cl.y), 0).xy - rc;
      if (max(max(p12.x, p12.z), p3.x) * ppu < -0.5f) {
        break;
      }
      const uint code = slug_root_code(p12.y, p12.w, p3.y);
      if (code != 0u) {
        const float2 r = slug_solve_h(p12, p3) * ppu;
        if ((code & 1u) != 0u) {
          xcov += saturate(r.x + 0.5f);
          xwgt = max(xwgt, saturate(1.0f - abs(r.x) * 2.0f));
        }
        if (code > 1u) {
          xcov -= saturate(r.y + 0.5f);
          xwgt = max(xwgt, saturate(1.0f - abs(r.y) * 2.0f));
        }
      }
    }

    float ycov = 0.0f, ywgt = 0.0f;
    const uint2 vb = texelFetch(band_tex, slug_loc(at + uint(nh) + uint(bi.y)), 0).xy;
    for (uint j = 0u; j < vb.x; j++) {
      const int2 cl = slug_loc(texelFetch(band_tex, slug_loc(vb.y + j), 0).x);
      const float4 p12 = texelFetch(curve_tex, cl, 0) - rc.xyxy;
      const float2 p3 = texelFetch(curve_tex, int2(cl.x + 1, cl.y), 0).xy - rc;
      if (max(max(p12.y, p12.w), p3.y) * ppu < -0.5f) {
        break;
      }
      const uint code = slug_root_code(p12.x, p12.z, p3.x);
      if (code != 0u) {
        const float2 r = slug_solve_v(p12, p3) * ppu;
        if ((code & 1u) != 0u) {
          ycov -= saturate(r.x + 0.5f);
          ywgt = max(ywgt, saturate(1.0f - abs(r.x) * 2.0f));
        }
        if (code > 1u) {
          ycov += saturate(r.y + 0.5f);
          ywgt = max(ywgt, saturate(1.0f - abs(r.y) * 2.0f));
        }
      }
    }
    const float cov = max(abs(xcov * xwgt + ycov * ywgt) / max(xwgt + ywgt, 1.0f / 65536.0f),
                          min(abs(xcov), abs(ycov)));
    return saturate(cov);
  }

  /* uv: the source rect in texels (x, y, w, h) of a premultiplied image; p.y alpha, p.z 1 =
   * nearest. Bilinear like gpu_raster.c (texel centers at .5), clamped to the source rect so
   * neighbours never bleed. */
  float4 image(QuadOut v, float2 s) const
  {
    const float4 R = v.rect;
    const float2 k = v.uv.zw / R.zw;
    const float2 lo = floor(v.uv.xy), hi = max(lo, ceil(v.uv.xy + v.uv.zw) - 1.0f);
    if (v.p.w > 0.5f) {
      /* NV12 video frame (p.w: 1 BT.601, 2 BT.709), as gpu_raster.c raster_nv12: luma bilinear
       * (or nearest), chroma bilinear at half resolution, or each pixel's own pair at 1:1. */
      const float2 u = v.uv.xy + (s - R.xy) * k;
      float y;
      if (v.p.z > 0.5f) {
        y = texelFetch(rgba_tex, int2(clamp(floor(u), lo, hi)), 0).r;
      }
      else {
        const float2 t = u - 0.5f, t0 = floor(t), f = t - t0;
        const int2 a = int2(clamp(t0, lo, hi)), b = int2(clamp(t0 + 1.0f, lo, hi));
        y = mix(mix(texelFetch(rgba_tex, int2(a.x, a.y), 0).r,
                    texelFetch(rgba_tex, int2(b.x, a.y), 0).r,
                    f.x),
                mix(texelFetch(rgba_tex, int2(a.x, b.y), 0).r,
                    texelFetch(rgba_tex, int2(b.x, b.y), 0).r,
                    f.x),
                f.y);
      }
      const bool unscaled = all(abs(k - 1.0f) < 1e-4f) && all(R.xy == floor(R.xy)) &&
                            all(v.uv.xy == floor(v.uv.xy));
      const float2 tc = unscaled ? floor(u * 0.5f) : u * 0.5f - 0.5f;
      const float2 c0 = floor(tc), fc = tc - c0;
      const float2 clo = floor(lo * 0.5f), chi = floor(hi * 0.5f);
      const int2 ca = int2(clamp(c0, clo, chi)), cb = int2(clamp(c0 + 1.0f, clo, chi));
      const float2 cbcr = mix(mix(texelFetch(uv_tex, int2(ca.x, ca.y), 0).xy,
                                  texelFetch(uv_tex, int2(cb.x, ca.y), 0).xy,
                                  fc.x),
                              mix(texelFetch(uv_tex, int2(ca.x, cb.y), 0).xy,
                                  texelFetch(uv_tex, int2(cb.x, cb.y), 0).xy,
                                  fc.x),
                              fc.y) -
                          128.0f / 255.0f;
      const float l = 1.164383f * (y - 16.0f / 255.0f);
      const float4 m = v.p.w > 1.5f ? float4(1.792741f, 0.213249f, 0.532909f, 2.112402f) :
                                      float4(1.596027f, 0.391762f, 0.812968f, 2.017232f);
      const float3 rgb = saturate(float3(
          l + m.x * cbcr.y, l - m.y * cbcr.x - m.z * cbcr.y, l + m.w * cbcr.x));
      return float4(rgb, 1.0f) * v.p.y;
    }
    if (v.p.z > 0.5f) {
      const int2 t = int2(clamp(floor(v.uv.xy + (s - R.xy) * k), lo, hi));
      return texelFetch(rgba_tex, t, 0) * v.p.y;
    }
    const float2 t = v.uv.xy + (s - R.xy) * k - 0.5f;
    const float2 t0 = floor(t), f = t - t0;
    const int2 a = int2(clamp(t0, lo, hi)), b = int2(clamp(t0 + 1.0f, lo, hi));
    const float4 top = mix(
        texelFetch(rgba_tex, int2(a.x, a.y), 0), texelFetch(rgba_tex, int2(b.x, a.y), 0), f.x);
    const float4 bot = mix(
        texelFetch(rgba_tex, int2(a.x, b.y), 0), texelFetch(rgba_tex, int2(b.x, b.y), 0), f.x);
    return mix(top, bot, f.y) * v.p.y;
  }

  /* The premultiplied color of an instance at pixel center s. */
  float4 quad_color(QuadOut v, float2 s) const
  {
    const int kind = int(v.p.x);
    const float4 R = v.rect;

    if (kind == K_RECT) {
      const float2 px = s - 0.5f;
      const float2 lo = max(R.xy, px), hi = min(R.xy + R.zw, px + 1.0f);
      const float2 cv = saturate(hi - lo);
      return premul(v.c0, cv.x * cv.y);
    }
    if (kind == K_WIDGET) {
      return widget(v, s);
    }
    if (kind == K_DOTGRID) {
      return dot_grid(v, s);
    }
    if (kind == K_ELLIPSE) {
      const float lw = v.p.y;
      const float2 dd = s - R.xy;
      float dist;
      if (abs(R.z - R.w) < 1e-3f) {
        dist = length(dd) - R.z;
      }
      else {
        const float2 n = dd / R.zw;
        const float k = length(n);
        const float g = length(n / R.zw);
        dist = g > 0.0f ? (k - 1.0f) * k / g : -min(R.z, R.w);
      }
      const float cov = lw > 0.0f ? saturate(lw * 0.5f - abs(dist) + 0.5f) : saturate(0.5f - dist);
      return premul(v.c0, cov);
    }
    if (kind == K_LINE) {
      const float2 a = R.xy, vv = R.zw - R.xy;
      const float2 wv = s - a;
      const float t = saturate(dot(wv, vv) / dot(vv, vv));
      const float d = length(wv - vv * t) - v.p.y;
      return premul(v.c0, saturate(0.5f - d));
    }
    if (kind == K_MASK) {
      const int2 texel = int2(v.uv.xy) + int2(floor(s) - R.xy);
      return premul(v.c0, texelFetch(mask_tex, texel, 0).r);
    }
    if (kind == K_SLUG) {
      /* rect: pen x, baseline y, pixels per font unit, italic shear */
      const float ey = (R.y - s.y) / R.z;
      const float ex = (s.x - R.x) / R.z - R.w * ey;
      const float cov = slug_coverage(
          float2(ex, ey), R.z, v.c1, uint(v.uv.x), int(v.uv.y), int(v.uv.z));
      /* same lift as the CPU glyph cache (gamma 1/1.45, like GDI's grayscale AA) */
      return premul(v.c0, pow(cov, 1.0f / 1.45f));
    }
    if (kind == K_IMAGE) {
      return image(v, s);
    }
    if (kind == K_SHADOW) {
      return shadow(v, s);
    }
    if (kind == K_GRADIENT) {
      const float2 uv = saturate((s - R.xy) / R.zw);
      const float4 left = mix(v.c0, v.c3, uv.y), right = mix(v.c1, v.c2, uv.y);
      return premul(mix(left, right, uv.x), 1.0f);
    }
    if (kind == K_HSV) {
      const float2 dd = s - R.xy;
      const float dist = length(dd);
      const float cov = saturate(R.z - dist + 0.5f);
      const float hue = atan(dd.x, -dd.y) * 0.15915494309189535f + 0.5f;
      return premul(float4(hsv_to_rgb(hue, min(dist / R.z, 1.0f), R.w), 1.0f), cov);
    }
    if (kind == K_SPHERE) {
      const float2 n2 = float2(s.x - R.x, -(s.y - R.y)) / R.z;
      const float d2 = dot(n2, n2);
      const float cov = saturate((1.0f - sqrt(d2)) * R.z + 0.5f);
      const float3 n = float3(n2, sqrt(max(0.0f, 1.0f - d2)));
      const float diff = max(0.0f, dot(n, v.c1.xyz));
      float spec = max(0.0f, dot(n, v.c2.xyz));
      spec = pow(spec, 16.0f); /* the software raster squares 2x then takes ^4: ^16 */
      return premul(float4(v.c0.rgb * (0.12f + 0.88f * diff) + 0.6f * spec, v.c0.a), cov);
    }
    return float4(0.0f, 0.0f, 0.0f, 0.0f);
  }
};

/** \} */

/* -------------------------------------------------------------------- */
/** \name Instanced quads
 * \{ */

[[vertex]] void quad_vert([[resource_table]] const Resources &srt,
                          [[vertex_id]] const int vid,
                          [[in]] const Inst &inst,
                          [[out]] QuadOut &v_out,
                          [[position]] float4 &out_pos)
{
  const float2 t = float2(float(vid & 1), float(vid >> 1));
  out_pos = srt.to_clip(mix(inst.bounds.xy, inst.bounds.zw, t));
  v_out.rect = inst.rect;
  v_out.c0 = inst.color0;
  v_out.c1 = inst.color1;
  v_out.c2 = inst.color2;
  v_out.c3 = inst.color3;
  v_out.p = inst.params;
  v_out.uv = inst.extra;
}

[[fragment]] void quad_frag([[resource_table]] const Resources &srt,
                            [[in]] const QuadOut &v,
                            [[frag_coord]] const float4 frag_co,
                            [[out]] FragOut &frag_out)
{
  frag_out.color = srt.quad_color(v, frag_co.xy);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Triangles and meshes
 * \{ */

[[vertex]] void tri_vert([[resource_table]] const Resources &srt,
                         [[in]] const TriIn &v_in,
                         [[out]] TriOut &v_out,
                         [[position]] float4 &out_pos)
{
  out_pos = srt.to_clip(v_in.position);
  v_out.color = v_in.color;
  v_out.clip = v_in.clip;
}

[[fragment]] void tri_frag([[in]] const TriOut &v_out,
                           [[frag_coord]] const float4 frag_co,
                           [[out]] FragOut &frag_out)
{
  const float4 clip = v_out.clip;
  if (frag_co.x < clip.x || frag_co.y < clip.y || frag_co.x >= clip.z || frag_co.y >= clip.w) {
    gpu_discard_fragment();
  }
  frag_out.color = premul(v_out.color, 1.0f);
}

/* Textured triangle meshes (BUI_raster_mesh: Dear ImGui's ImDrawList), clipped by the scissor.
 * Output premultiplied, so the shared blend state (ONE, ONE_MINUS_SRC_ALPHA) gives ImGui's
 * SRC_ALPHA, ONE_MINUS_SRC_ALPHA result. */
[[vertex]] void mesh_vert([[resource_table]] const Resources &srt,
                          [[in]] const MeshIn &v_in,
                          [[out]] MeshOut &v_out,
                          [[position]] float4 &out_pos)
{
  out_pos = srt.to_clip(v_in.position);
  v_out.uv = v_in.texcoord;
  v_out.color = v_in.color;
}

[[fragment]] void mesh_frag([[resource_table]] const Resources &srt,
                            [[in]] const MeshOut &v_out,
                            [[out]] FragOut &frag_out)
{
  frag_out.color = premul(v_out.color * texture(srt.mesh_tex, v_out.uv), 1.0f);
}

/** \} */

}  // namespace bui::ui

PipelineGraphic bui_quad(bui::ui::quad_vert, bui::ui::quad_frag);
PipelineGraphic bui_tri(bui::ui::tri_vert, bui::ui::tri_frag);
PipelineGraphic bui_mesh(bui::ui::mesh_vert, bui::ui::mesh_frag);
