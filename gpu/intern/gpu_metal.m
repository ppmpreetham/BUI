/* BUI GPU renderer: the Metal backend of gpu_device.c (macOS).
 *
 * Every primitive is one instance of the uber-shader in gpu/shaders/bui_ui.bsl.hh, compiled at
 * run time with its MSL prelude (newLibraryWithSource, on the device's worker thread) and drawn
 * into a persistent frame texture, so damage-region redraws work as on the other backends.
 * Ported from Blender's Metal backend:
 *  - present as source/blender/gpu/metal/mtl_context.mm present() and
 *    intern/ghost/intern/GHOST_ContextMTL.mm: the frame is drawn into the drawable as one
 *    fullscreen triangle in its own command buffer (the layer is framebufferOnly), at most
 *    MTL_MAX_DRAWABLES in flight, fewer while the measured latency is high;
 *  - uploads as mtl_texture.mm update_sub: the data goes into a per-frame scratch buffer
 *    (mtl_memory.mm MTLScratchBufferManager, MTL_NUM_SAFE_FRAMES of them), then
 *    copyFromBuffer:toTexture: on the frame's command buffer, ordered with the draws around it;
 *  - one command buffer per frame with render and blit encoders begun lazily and ended when the
 *    other kind is needed (mtl_command_buffer.mm ensure_begin_*).
 * Differences from Blender, for BUI's CPU parity: BGRA8Unorm (not RGBA16Float EDR) in the sRGB
 * colour space, as the CPU raster's CGImage is tagged, and premultiplied ONE, ONE_MINUS_SRC_ALPHA
 * blending; a device that cannot start reports it (BUI_GPU_DEBUG) and the CPU raster carries on.
 *
 * The window handle is a CAMetalLayer the host made its view's layer (NULL: offscreen). Effects
 * and drawing into render targets are not supported yet: fx_build says so and the caller draws
 * its fallback.
 *
 * Memory: manual retain / release (compiled with -fno-objc-arc), as kit_window_cocoa.m.
 * Threads: init runs on the device's worker thread, every other op on the thread that draws.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#if defined(__APPLE__) && defined(BUI_GPU) /* BUI_GPU: features.json */

#  import <Metal/Metal.h>
#  import <QuartzCore/CAMetalLayer.h>

#  include "gpu_device.h"

#  include <mach/mach_time.h>
#  include <os/lock.h>
#  include <pthread.h>
#  include <stdio.h>
#  include <stdlib.h>
#  include <string.h>
#  include <unistd.h>

/* bui_ui_msl[]: the uber-shader for Metal (generated, gpu/CMakeLists.txt) */
#  include "bui_ui_msl.h"

/* mtl_common.hh */
#  define MTL_MAX_DRAWABLES 3
#  define MTL_NUM_SAFE_FRAMES (MTL_MAX_DRAWABLES + 1)
#  define MTL_FRAME_AVERAGE_COUNT 15

#  define SCRATCH_INITIAL ((size_t)1 << 20)
#  define SCRATCH_ALIGN 256 /* mtl_memory.mm allocate_range_aligned */

/* shader_tool's MSL entry points: vertex data in buffer 0, uniform n in buffer 1 + n */
#  define VERTEX_BUFFER 0
#  define FRAME_BUFFER 1

struct BuiGpuTex {
  id<MTLTexture> tex;
  int bpp; /* bytes per texel */
};

/* One frame's upload memory: reused MTL_NUM_SAFE_FRAMES frames later if the command buffer that
 * read it has completed, else left to that command buffer and replaced. */
typedef struct Scratch {
  id<MTLBuffer> buf; /* shared storage */
  size_t used;
  id<MTLCommandBuffer> reader;
} Scratch;

/* A scratch allocation. */
typedef struct Span {
  id<MTLBuffer> buf;
  size_t offset;
  uint8_t *ptr;
} Span;

typedef struct Mtl {
  id<MTLDevice> dev;
  id<MTLCommandQueue> queue;
  /* by batch kind: BUI_BATCH_QUADS, BUI_BATCH_TRIS, BUI_BATCH_MESH */
  id<MTLRenderPipelineState> pso[3];
  id<MTLRenderPipelineState> present, clear;
  id<MTLSamplerState> linear, nearest;
  id<MTLTexture> zero_u; /* 1x1 RG32Uint: the Slug band slot before Slug starts */

  id<MTLTexture> frame; /* the persistent frame target */
  int tw, th;
  CAMetalLayer *layer; /* NULL: offscreen */
  int layer_ready;

  id<MTLCommandBuffer> cmd; /* this frame's command buffer (NULL until something is encoded) */
  id<MTLRenderCommandEncoder> render;
  id<MTLBlitCommandEncoder> blit;
  Scratch ring[MTL_NUM_SAFE_FRAMES];
  int cur;
  id<MTLCommandBuffer> last_present;

  /* present() pacing (mtl_context.mm), written by completion handlers */
  int in_flight;  /* atomic */
  int lost;       /* atomic: a command buffer failed, or work could not be encoded */
  int running;    /* atomic: committed command buffers whose handler hasn't run */
  int lose_once;  /* BUI_GPU_LOSE_DEVICE: the first present reports a lost device (1), or its
                   * command buffer fails after it returned (2) */
  os_unfair_lock latency_lock;
  int64_t latency_us[MTL_FRAME_AVERAGE_COUNT];
  int64_t avg_latency_us; /* atomic */
} Mtl;

#  define DEV(g) ((Mtl *)(g)->dev)

#  define RELEASE(o) \
    do { \
      [(o) release]; \
      (o) = nil; \
    } while (0)

static MTLPixelFormat mtl_format(BuiGpuFormat fmt)
{
  static const MTLPixelFormat map[] = {
      MTLPixelFormatR8Unorm,     MTLPixelFormatRG8Unorm,     MTLPixelFormatBGRA8Unorm,
      MTLPixelFormatRGBA8Unorm,  MTLPixelFormatRGBA16Float,  MTLPixelFormatRGBA32Float,
      MTLPixelFormatRG32Uint,
  };
  return map[fmt];
}

static int format_bpp(BuiGpuFormat fmt)
{
  static const int map[] = {1, 2, 4, 4, 8, 16, 8};
  return map[fmt];
}

static int64_t now_us(void)
{
  static mach_timebase_info_data_t tb;
  if (tb.denom == 0) {
    mach_timebase_info(&tb);
  }
  return (int64_t)(mach_absolute_time() * tb.numer / tb.denom / 1000);
}

/* -------------------------------------------------------------------- */
/** \name The command queue: one per process (GHOST_ContextMTL's shared queue)
 * \{ */

static pthread_mutex_t g_queue_lock = PTHREAD_MUTEX_INITIALIZER;
static id<MTLCommandQueue> g_queue = nil;
static int g_queue_users = 0;

/* The shared queue when it is on `dev`, else one of the device's own. */
static id<MTLCommandQueue> queue_acquire(id<MTLDevice> dev)
{
  pthread_mutex_lock(&g_queue_lock);
  id<MTLCommandQueue> q = nil;
  if (!g_queue) {
    g_queue = [dev newCommandQueue];
  }
  if (g_queue && g_queue.device == dev) {
    g_queue_users++;
    q = [g_queue retain];
  }
  else {
    q = [dev newCommandQueue];
  }
  pthread_mutex_unlock(&g_queue_lock);
  return q;
}

static void queue_release(id<MTLCommandQueue> q)
{
  pthread_mutex_lock(&g_queue_lock);
  if (q && q == g_queue && --g_queue_users == 0) {
    RELEASE(g_queue);
  }
  [q release];
  pthread_mutex_unlock(&g_queue_lock);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Device (worker thread)
 * \{ */

/* GHOST_ContextMTL::metalInit's blit, and the clear of a rect of the frame: fullscreen
 * triangles. The frame is read texel for texel (the drawable is the frame's size). */
static const char k_present_msl[] =
    "using namespace metal;\n"
    "vertex float4 bui_present_vs(uint v [[vertex_id]]) {\n"
    "  return float4(float(v & 1u) * 4.0f - 1.0f, float(v >> 1u) * 4.0f - 1.0f, 0.0f, 1.0f);\n"
    "}\n"
    "fragment float4 bui_present_ps(float4 pos [[position]],\n"
    "                               texture2d<float> frame [[texture(0)]]) {\n"
    "  return frame.read(uint2(pos.xy));\n"
    "}\n"
    "fragment float4 bui_clear_ps() {\n"
    "  return float4(0.0f, 0.0f, 0.0f, 0.0f);\n"
    "}\n";

/* The device BUI_gpu_adapter() names: the layer's when the host set one, else for
 * BUI_GPU_ADAPTER_HIGH_PERFORMANCE the first that is not low-power (the discrete GPU of an
 * Intel Mac with two), else the system's default. Retained. */
static id<MTLDevice> device_pick(CAMetalLayer *layer)
{
  if (layer && layer.device) {
    return [layer.device retain];
  }
  if (BUI_gpu_adapter() == BUI_GPU_ADAPTER_HIGH_PERFORMANCE) {
    NSArray<id<MTLDevice>> *all = MTLCopyAllDevices();
    id<MTLDevice> pick = nil;
    for (id<MTLDevice> d in all) {
      if (!d.lowPower) {
        pick = [d retain];
        break;
      }
    }
    [all release];
    if (pick) {
      return pick;
    }
  }
  return MTLCreateSystemDefaultDevice();
}

static id<MTLFunction> function(id<MTLLibrary> lib, const char *name)
{
  return [lib newFunctionWithName:[NSString stringWithUTF8String:name]];
}

/* A pipeline drawing into BGRA8Unorm: premultiplied source-over, or (`blend` 0) replacing. */
static id<MTLRenderPipelineState> pipeline(id<MTLDevice> dev, id<MTLLibrary> lib, const char *vs,
                                           const char *ps, MTLVertexDescriptor *vd, int blend)
{
  MTLRenderPipelineDescriptor *desc = [[[MTLRenderPipelineDescriptor alloc] init] autorelease];
  id<MTLFunction> v = function(lib, vs), f = function(lib, ps);
  desc.vertexFunction = v;
  desc.fragmentFunction = f;
  desc.vertexDescriptor = vd;
  MTLRenderPipelineColorAttachmentDescriptor *ca = desc.colorAttachments[0];
  ca.pixelFormat = MTLPixelFormatBGRA8Unorm;
  if (blend) {
    ca.blendingEnabled = YES;
    ca.sourceRGBBlendFactor = ca.sourceAlphaBlendFactor = MTLBlendFactorOne;
    ca.destinationRGBBlendFactor = ca.destinationAlphaBlendFactor =
        MTLBlendFactorOneMinusSourceAlpha;
  }
  NSError *err = nil;
  id<MTLRenderPipelineState> pso = v && f ? [dev newRenderPipelineStateWithDescriptor:desc
                                                                               error:&err] :
                                            nil;
  [v release];
  [f release];
  if (!pso && bui_gpu_debug()) {
    fprintf(stderr, "bui gpu: Metal pipeline %s: %s\n", ps,
            err ? [[err localizedDescription] UTF8String] : "function not found");
  }
  return pso;
}

/* Vertex layouts by batch kind in buffer VERTEX_BUFFER (the [[attribute(n)]] locations of
 * bui_ui.bsl.hh), as gpu_dx.c's input layouts. */
typedef struct VertexAttr {
  MTLVertexFormat format;
  size_t offset;
} VertexAttr;
#  define INST(i) {MTLVertexFormatFloat4, (i) * sizeof(float[4])}
static const VertexAttr k_quad[] = {INST(0), INST(1), INST(2), INST(3),
                                    INST(4), INST(5), INST(6), INST(7)};
#  undef INST
static const VertexAttr k_tri[] = {{MTLVertexFormatFloat2, offsetof(BuiGpuTriV, x)},
                                   {MTLVertexFormatFloat4, offsetof(BuiGpuTriV, c)},
                                   {MTLVertexFormatFloat4, offsetof(BuiGpuTriV, clip)}};
static const VertexAttr k_mesh[] = {
    {MTLVertexFormatFloat2, offsetof(BuiMeshVertex, x)},
    {MTLVertexFormatFloat2, offsetof(BuiMeshVertex, u)},
    {MTLVertexFormatUChar4Normalized, offsetof(BuiMeshVertex, col)}, /* RGBA8, as R8G8B8A8_UNORM */
};
static const struct {
  const VertexAttr *attrs;
  int n;
  size_t stride;
} k_layouts[3] = {
    {k_quad, 8, sizeof(BuiGpuInst)},
    {k_tri, 3, sizeof(BuiGpuTriV)},
    {k_mesh, 3, sizeof(BuiMeshVertex)},
};

static MTLVertexDescriptor *vertex_layout(BuiGpuBatchKind k)
{
  MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
  vd.layouts[VERTEX_BUFFER].stride = k_layouts[k].stride;
  vd.layouts[VERTEX_BUFFER].stepFunction = k == BUI_BATCH_QUADS ?
                                               MTLVertexStepFunctionPerInstance :
                                               MTLVertexStepFunctionPerVertex;
  for (int i = 0; i < k_layouts[k].n; i++) {
    vd.attributes[i].format = k_layouts[k].attrs[i].format;
    vd.attributes[i].offset = k_layouts[k].attrs[i].offset;
    vd.attributes[i].bufferIndex = VERTEX_BUFFER;
  }
  return vd;
}

static id<MTLLibrary> library(id<MTLDevice> dev, const char *src)
{
  MTLCompileOptions *opt = [[[MTLCompileOptions alloc] init] autorelease];
  opt.languageVersion = MTLLanguageVersion2_0;
  NSError *err = nil;
  id<MTLLibrary> lib = [dev newLibraryWithSource:[NSString stringWithUTF8String:src]
                                         options:opt
                                           error:&err];
  if (!lib && bui_gpu_debug()) {
    fprintf(stderr, "bui gpu: Metal shader: %s\n", [[err localizedDescription] UTF8String]);
  }
  return lib;
}

static id<MTLSamplerState> sampler(id<MTLDevice> dev, MTLSamplerMinMagFilter filter)
{
  MTLSamplerDescriptor *sd = [[[MTLSamplerDescriptor alloc] init] autorelease];
  sd.minFilter = sd.magFilter = filter;
  sd.sAddressMode = sd.tAddressMode = MTLSamplerAddressModeClampToEdge;
  return [dev newSamplerStateWithDescriptor:sd];
}

static int mtl_init(BuiGpu *g)
{
  @autoreleasepool {
    Mtl *m = (Mtl *)calloc(1, sizeof(Mtl));
    if (!m) {
      return 0;
    }
    g->dev = m;
    m->latency_lock = OS_UNFAIR_LOCK_INIT;
    const char *lose = getenv("BUI_GPU_LOSE_DEVICE");
    m->lose_once = lose && (lose[0] == '1' || lose[0] == '2') ? lose[0] - '0' : 0;
    m->layer = (CAMetalLayer *)g->handle;
    m->dev = device_pick(m->layer);
    if (!m->dev) {
      return bui_gpu_fail("MTLCreateSystemDefaultDevice", 0);
    }
    if (bui_gpu_debug()) {
      fprintf(stderr, "bui gpu: Metal on %s\n", [m->dev.name UTF8String]);
    }
    m->queue = queue_acquire(m->dev);
    id<MTLLibrary> lib = library(m->dev, bui_ui_msl);
    id<MTLLibrary> blit = library(m->dev, k_present_msl);
    if (!m->queue || !lib || !blit) {
      [lib release];
      [blit release];
      return bui_gpu_fail("Metal shaders", 0);
    }
    static const char *const stages[3][2] = {{"bui_quad_vert", "bui_quad_frag"},
                                             {"bui_tri_vert", "bui_tri_frag"},
                                             {"bui_mesh_vert", "bui_mesh_frag"}};
    for (int k = 0; k < 3; k++) {
      m->pso[k] = pipeline(m->dev, lib, stages[k][0], stages[k][1],
                           vertex_layout((BuiGpuBatchKind)k), 1);
    }
    m->present = pipeline(m->dev, blit, "bui_present_vs", "bui_present_ps", nil, 0);
    m->clear = pipeline(m->dev, blit, "bui_present_vs", "bui_clear_ps", nil, 0);
    [lib release];
    [blit release];
    m->linear = sampler(m->dev, MTLSamplerMinMagFilterLinear);
    m->nearest = sampler(m->dev, MTLSamplerMinMagFilterNearest);
    MTLTextureDescriptor *zd = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatRG32Uint
                                     width:1
                                    height:1
                                 mipmapped:NO];
    zd.storageMode = MTLStorageModePrivate;
    m->zero_u = [m->dev newTextureWithDescriptor:zd];
    if (!m->pso[0] || !m->pso[1] || !m->pso[2] || !m->present || !m->clear || !m->linear ||
        !m->nearest || !m->zero_u)
    {
      return bui_gpu_fail("Metal pipelines", 0);
    }
    g->max_tex = [m->dev supportsFamily:MTLGPUFamilyApple3] ||
                         [m->dev supportsFamily:MTLGPUFamilyMac2] ?
                     16384 :
                     8192;
    return 1;
  }
}

static void end_encoders(Mtl *m)
{
  if (m->render) {
    [m->render endEncoding];
    RELEASE(m->render);
  }
  if (m->blit) {
    [m->blit endEncoding];
    RELEASE(m->blit);
  }
}

static void mtl_exit(BuiGpu *g)
{
  Mtl *m = DEV(g);
  @autoreleasepool {
    end_encoders(m);
    RELEASE(m->cmd); /* never committed: its work is dropped with the device */
    [m->last_present waitUntilCompleted];
    for (int i = 0; i < MTL_NUM_SAFE_FRAMES; i++) {
      [m->ring[i].reader waitUntilCompleted];
      RELEASE(m->ring[i].reader);
      RELEASE(m->ring[i].buf);
    }
    while (__atomic_load_n(&m->running, __ATOMIC_ACQUIRE) > 0) {
      usleep(1000); /* the last completion handlers still read `m` */
    }
    RELEASE(m->last_present);
    for (int k = 0; k < 3; k++) {
      RELEASE(m->pso[k]);
    }
    RELEASE(m->present);
    RELEASE(m->clear);
    RELEASE(m->linear);
    RELEASE(m->nearest);
    RELEASE(m->zero_u);
    RELEASE(m->frame);
    queue_release(m->queue);
    m->queue = nil;
    RELEASE(m->dev);
  }
  free(m);
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Command buffer and upload memory
 * \{ */

/* Work of this frame could not be encoded: the next present reports a lost device, so the CPU
 * raster redraws everything. */
static void device_lose(Mtl *m)
{
  __atomic_store_n(&m->lost, 1, __ATOMIC_RELEASE);
}

/* MTLContext::latency_resolve_average (completion handlers), with the new sample counted too. */
static void latency_add(Mtl *m, int64_t us)
{
  os_unfair_lock_lock(&m->latency_lock);
  int64_t sum = 0, n = 0;
  for (int i = MTL_FRAME_AVERAGE_COUNT - 1; i > 0; i--) {
    m->latency_us[i] = m->latency_us[i - 1];
    sum += m->latency_us[i];
    n += m->latency_us[i] > 0;
  }
  m->latency_us[0] = us;
  sum += us;
  n += us > 0;
  __atomic_store_n(&m->avg_latency_us, n > 0 ? sum / n : 0, __ATOMIC_RELEASE);
  os_unfair_lock_unlock(&m->latency_lock);
}

/* Commits `cmd`, noting when it is done and whether it failed. `drawable`: it presents one, which
 * counts for the pacing. `fail`: it counts as failed (a test). */
static void commit(Mtl *m, id<MTLCommandBuffer> cmd, int drawable, int fail)
{
  __atomic_add_fetch(&m->running, 1, __ATOMIC_ACQ_REL);
  __atomic_add_fetch(&m->in_flight, drawable, __ATOMIC_ACQ_REL);
  const int64_t submitted = now_us();
  [cmd addCompletedHandler:^(id<MTLCommandBuffer> cb) {
    if (fail || cb.status == MTLCommandBufferStatusError) {
      device_lose(m);
    }
    if (drawable) {
      latency_add(m, now_us() - submitted);
      __atomic_sub_fetch(&m->in_flight, 1, __ATOMIC_ACQ_REL);
    }
    __atomic_sub_fetch(&m->running, 1, __ATOMIC_ACQ_REL); /* last: mtl_exit frees `m` at 0 */
  }];
  [cmd commit];
}

/* This frame's command buffer, begun on first use. It retains what is encoded into it until it
 * completes, so resources are released at once. Blender's MTLSafeFreeList guards its reuse pools;
 * only the scratch ring is pooled here. */
static id<MTLCommandBuffer> frame_cmd(Mtl *m)
{
  if (!m->cmd) {
    m->cmd = [[m->queue commandBuffer] retain];
  }
  return m->cmd;
}

/* Ends this frame's command buffer: committed, and its scratch buffer kept until it completes.
 * The next frame takes the next scratch buffer, or a new one if that is still on the GPU: Blender
 * relies on present's drawable limit there, which unpresented frames (offscreen, readback) lack. */
static id<MTLCommandBuffer> frame_commit(Mtl *m)
{
  end_encoders(m);
  id<MTLCommandBuffer> cmd = m->cmd;
  if (!cmd) {
    return nil;
  }
  m->cmd = nil;
  commit(m, cmd, 0, 0);
  Scratch *s = &m->ring[m->cur];
  [s->reader release];
  s->reader = cmd; /* takes the reference */
  m->cur = (m->cur + 1) % MTL_NUM_SAFE_FRAMES;
  s = &m->ring[m->cur];
  if (s->reader && s->reader.status < MTLCommandBufferStatusCompleted) {
    RELEASE(s->buf);
  }
  RELEASE(s->reader);
  s->used = 0;
  return cmd;
}

/* `size` bytes of this frame's scratch buffer. A full buffer is replaced by a bigger one, as
 * MTLCircularBuffer grows: the old one lives until the op's autorelease pool ends (spans of it
 * may not be encoded yet), then as long as the command buffer that reads it. */
static Span scratch(Mtl *m, size_t size)
{
  Scratch *s = &m->ring[m->cur];
  const size_t at = (s->used + SCRATCH_ALIGN - 1) & ~(size_t)(SCRATCH_ALIGN - 1);
  if (!s->buf || at + size > s->buf.length) {
    size_t cap = s->buf ? s->buf.length * 2 : SCRATCH_INITIAL;
    while (cap < size) {
      cap *= 2;
    }
    [s->buf autorelease];
    s->buf = [m->dev newBufferWithLength:cap options:MTLResourceStorageModeShared];
    s->used = size;
    Span sp = {s->buf, 0, s->buf ? (uint8_t *)s->buf.contents : NULL};
    return sp;
  }
  s->used = at + size;
  Span sp = {s->buf, at, (uint8_t *)s->buf.contents + at};
  return sp;
}

static id<MTLBlitCommandEncoder> blit_encoder(Mtl *m)
{
  if (m->render) {
    [m->render endEncoding];
    RELEASE(m->render);
  }
  if (!m->blit) {
    m->blit = [[frame_cmd(m) blitCommandEncoder] retain];
  }
  return m->blit;
}

/* A render pass on `tex` that clears it to `rgba`, then ends (GHOST's clear on create). 0 when it
 * could not be encoded. */
static int clear_pass(Mtl *m, id<MTLTexture> tex, const float rgba[4])
{
  end_encoders(m);
  MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
  pd.colorAttachments[0].texture = tex;
  pd.colorAttachments[0].loadAction = MTLLoadActionClear;
  pd.colorAttachments[0].storeAction = MTLStoreActionStore;
  pd.colorAttachments[0].clearColor = MTLClearColorMake(rgba[0], rgba[1], rgba[2], rgba[3]);
  id<MTLRenderCommandEncoder> e = [frame_cmd(m) renderCommandEncoderWithDescriptor:pd];
  if (!e) {
    device_lose(m);
    return 0;
  }
  [e endEncoding];
  return 1;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Textures and effects
 * \{ */

static void mtl_tex_free(BuiGpu *g, BuiGpuTex *t)
{
  (void)g;
  [t->tex release]; /* command buffers that sample it keep it until they complete */
  free(t);
}

/* MTLTexture::update_sub: through this frame's scratch memory and its blit encoder, so the
 * update lands between the draws encoded before and after it. */
static int mtl_tex_update(BuiGpu *g, BuiGpuTex *t, int x, int y, int w, int h, const void *data,
                          int pitch)
{
  if (w <= 0 || h <= 0) {
    return 1;
  }
  Mtl *m = DEV(g);
  @autoreleasepool {
    const size_t row = (size_t)w * t->bpp;
    const Span sp = scratch(m, row * h);
    id<MTLBlitCommandEncoder> blit = sp.ptr ? blit_encoder(m) : nil;
    if (!blit) {
      device_lose(m); /* other rects of this texture may already be updated */
      return 0;
    }
    for (int r = 0; r < h; r++) {
      memcpy(sp.ptr + row * r, (const uint8_t *)data + (size_t)pitch * r, row);
    }
    [blit copyFromBuffer:sp.buf
             sourceOffset:sp.offset
        sourceBytesPerRow:row
      sourceBytesPerImage:row * h
               sourceSize:MTLSizeMake(w, h, 1)
                toTexture:t->tex
         destinationSlice:0
         destinationLevel:0
        destinationOrigin:MTLOriginMake(x, y, 0)];
  }
  return 1;
}

static BuiGpuTex *mtl_tex_create(BuiGpu *g, BuiGpuFormat fmt, int w, int h, const void *data,
                                 int pitch, int flags)
{
  Mtl *m = DEV(g);
  BuiGpuTex *t = (BuiGpuTex *)calloc(1, sizeof(BuiGpuTex));
  if (!t) {
    return NULL;
  }
  @autoreleasepool {
    MTLTextureDescriptor *td = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:mtl_format(fmt)
                                     width:w
                                    height:h
                                 mipmapped:NO];
    td.storageMode = MTLStorageModePrivate;
    td.usage = MTLTextureUsageShaderRead |
               ((flags & BUI_TEX_TARGET) ? MTLTextureUsageRenderTarget : 0);
    t->tex = [m->dev newTextureWithDescriptor:td];
    t->bpp = format_bpp(fmt);
    if (!t->tex) {
      free(t);
      return NULL;
    }
    if (flags & BUI_TEX_TARGET) {
      const float zero[4] = {0, 0, 0, 0};
      if (!clear_pass(m, t->tex, zero)) {
        mtl_tex_free(g, t);
        return NULL;
      }
    }
    else if (data && !mtl_tex_update(g, t, 0, 0, w, h, data, pitch)) {
      mtl_tex_free(g, t);
      return NULL;
    }
  }
  return t;
}

static void mtl_fx_free(BuiGpu *g, BuiGpuProg *p)
{
  (void)g;
  (void)p;
}

static BuiGpuProg *mtl_fx_build(BuiGpu *g, const BuiEffectView *v, char *log, size_t log_n)
{
  (void)g;
  (void)v;
  snprintf(log, log_n, "effects are not supported on Metal yet");
  return NULL;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Drawing + present
 * \{ */

/* GHOST_ContextMTL::metalUpdateFramebuffer: remade on size change, cleared. */
static int mtl_target(BuiGpu *g, int tw, int th)
{
  Mtl *m = DEV(g);
  @autoreleasepool {
    if (!m->frame || m->tw != tw || m->th != th) {
      end_encoders(m);
      RELEASE(m->frame);
      MTLTextureDescriptor *td = [MTLTextureDescriptor
          texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                       width:tw
                                      height:th
                                   mipmapped:NO];
      td.storageMode = MTLStorageModePrivate;
      td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
      m->frame = [m->dev newTextureWithDescriptor:td];
      if (!m->frame) {
        return 0;
      }
      m->tw = tw;
      m->th = th;
    }
    const float clear[4] = {0, 0, 0, g->alpha ? 0.0f : 1.0f};
    return clear_pass(m, m->frame, clear);
  }
}

static id<MTLTexture> tex_of(const BuiGpuTex *t, id<MTLTexture> fallback)
{
  return t ? t->tex : fallback;
}

static void scissor_full(Mtl *m)
{
  [m->render setScissorRect:(MTLScissorRect){0, 0, (NSUInteger)m->tw, (NSUInteger)m->th}];
}

/* A clip (x0, y0, x1, y1) inside the frame; 0 when nothing of it is. */
static int scissor_clip(Mtl *m, const int c[4])
{
  const int x0 = c[0] < 0 ? 0 : c[0], y0 = c[1] < 0 ? 0 : c[1];
  const int x1 = c[2] > m->tw ? m->tw : c[2], y1 = c[3] > m->th ? m->th : c[3];
  if (x1 <= x0 || y1 <= y0) {
    return 0;
  }
  [m->render setScissorRect:(MTLScissorRect){(NSUInteger)x0, (NSUInteger)y0,
                                             (NSUInteger)(x1 - x0), (NSUInteger)(y1 - y0)}];
  return 1;
}

/* The render encoder on the frame (its contents kept: only damaged regions are redrawn), with
 * what every batch kind shares bound. Nil when it could not be made. */
static id<MTLRenderCommandEncoder> render_encoder(BuiGpu *g)
{
  Mtl *m = DEV(g);
  if (m->render) {
    return m->render;
  }
  if (m->blit) {
    [m->blit endEncoding];
    RELEASE(m->blit);
  }
  MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
  pd.colorAttachments[0].texture = m->frame;
  pd.colorAttachments[0].loadAction = MTLLoadActionLoad;
  pd.colorAttachments[0].storeAction = MTLStoreActionStore;
  m->render = [[frame_cmd(m) renderCommandEncoderWithDescriptor:pd] retain];
  id<MTLRenderCommandEncoder> e = m->render;
  if (!e) {
    device_lose(m);
    return nil;
  }
  [e setViewport:(MTLViewport){0, 0, (double)m->tw, (double)m->th, 0, 1}];
  /* both stages: each entry point copies the uniforms into the shader's struct */
  const float frame[4] = {2.0f / (float)m->tw, 2.0f / (float)m->th, 0, 0};
  [e setVertexBytes:frame length:sizeof(frame) atIndex:FRAME_BUFFER];
  [e setFragmentBytes:frame length:sizeof(frame) atIndex:FRAME_BUFFER];
  id<MTLTexture> white = g->white->tex;
  [e setFragmentTexture:tex_of(g->mask.tex, white) atIndex:0];
  [e setFragmentTexture:tex_of(g->rgba.tex, white) atIndex:1];
  [e setFragmentTexture:tex_of(g->curve_tex, white) atIndex:2];
  [e setFragmentTexture:tex_of(g->band_tex, m->zero_u) atIndex:3];
  [e setFragmentTexture:white atIndex:4];
  [e setFragmentTexture:white atIndex:5];
  [e setFragmentSamplerState:m->linear atIndex:0];
  return e;
}

static void mtl_draw(BuiGpu *g)
{
  Mtl *m = DEV(g);
  @autoreleasepool {
    /* every batch kind's vertex data, and the mesh indices, in this frame's scratch memory */
    Span vb[3];
    for (int k = 0; k < 3; k++) {
      int n;
      const void *data = bui_gpu_batch_data(g, (BuiGpuBatchKind)k, &n);
      const size_t stride = k_layouts[k].stride;
      memset(&vb[k], 0, sizeof(vb[k]));
      if (n) {
        vb[k] = scratch(m, stride * n);
        if (!vb[k].ptr) {
          device_lose(m);
          return;
        }
        memcpy(vb[k].ptr, data, stride * n);
      }
    }
    Span ib = {nil, 0, NULL};
    if (g->n_mi) {
      ib = scratch(m, sizeof(uint32_t) * (size_t)g->n_mi);
      if (!ib.ptr) {
        device_lose(m);
        return;
      }
      memcpy(ib.ptr, g->mi, sizeof(uint32_t) * (size_t)g->n_mi);
    }

    id<MTLRenderCommandEncoder> e = render_encoder(g);
    if (!e) {
      return;
    }
    int cur = -1, scissored = 0;
    /* the encoder may outlive a draw, so what is bound at t1 is unknown here */
    BuiGpuTex *img = NULL;
    int img_bound = 0;
    for (int i = 0; i < g->n_b; i++) {
      const BuiGpuBatch *b = &g->b[i];
      if (b->count == 0) {
        continue;
      }
      if (b->kind == BUI_BATCH_FX) {
        /* phase 1 runs no effects (fx_build fails): only the clears of render targets */
        const BuiGpuFxCall *fc = &g->fx[b->first];
        const BuiGpuDevTex *dst = fc->dst ? bui_gpu_dtex(g, fc->dst) : NULL;
        if (!fc->effect && dst && dst->tex) {
          clear_pass(m, dst->tex->tex, g->fxf + fc->floats);
          e = render_encoder(g);
          if (!e) {
            return;
          }
          cur = -1;
          scissored = 0;
          img_bound = 0;
        }
        continue;
      }
      if ((int)b->kind != cur) {
        cur = (int)b->kind;
        [e setRenderPipelineState:m->pso[cur]];
        [e setVertexBuffer:vb[cur].buf offset:vb[cur].offset atIndex:VERTEX_BUFFER];
      }
      if (b->kind == BUI_BATCH_MESH) {
        if (!scissor_clip(m, b->clip)) {
          continue;
        }
        scissored = 1;
        [e setFragmentTexture:bui_gpu_dtex_tex(g, b->tex)->tex atIndex:4];
        [e setFragmentSamplerState:b->nearest ? m->nearest : m->linear atIndex:0];
        [e drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                      indexCount:(NSUInteger)b->count
                       indexType:MTLIndexTypeUInt32
                     indexBuffer:ib.buf
               indexBufferOffset:ib.offset + sizeof(uint32_t) * (size_t)b->first];
        continue;
      }
      if (scissored) {
        scissor_full(m);
        scissored = 0;
      }
      if (b->kind == BUI_BATCH_QUADS) {
        BuiGpuTex *uv;
        BuiGpuTex *want = bui_gpu_batch_image(g, b, &uv);
        if (!img_bound || want != img) {
          /* t1: the atlas, or a big image's own texture (t5: NV12 chroma) */
          img = want;
          img_bound = 1;
          [e setFragmentTexture:tex_of(img, g->white->tex) atIndex:1];
          [e setFragmentTexture:tex_of(uv, g->white->tex) atIndex:5];
        }
        [e setVertexBufferOffset:vb[cur].offset + sizeof(BuiGpuInst) * (size_t)b->first
                         atIndex:VERTEX_BUFFER];
        [e drawPrimitives:MTLPrimitiveTypeTriangleStrip
              vertexStart:0
              vertexCount:4
            instanceCount:(NSUInteger)b->count];
      }
      else {
        [e drawPrimitives:MTLPrimitiveTypeTriangle
              vertexStart:(NSUInteger)b->first
              vertexCount:(NSUInteger)b->count];
      }
    }
    if (scissored) {
      scissor_full(m);
    }
  }
}

static void mtl_clear(BuiGpu *g, const BuiGpuRect *r)
{
  Mtl *m = DEV(g);
  @autoreleasepool {
    id<MTLRenderCommandEncoder> e = render_encoder(g);
    const int c[4] = {r->x0, r->y0, r->x1, r->y1};
    if (e && scissor_clip(m, c)) {
      [e setRenderPipelineState:m->clear];
      [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      scissor_full(m);
    }
  }
}

/* GHOST_ContextMTL::createMetalLayer, on the host's layer (main thread): BGRA8Unorm in sRGB, as
 * the CPU raster's CGImage, so colours don't change with the renderer. The drawable follows the
 * frame's size at each present (the swap chain's slack size is the frame target's business). */
static int mtl_swap(BuiGpu *g, int cw, int ch)
{
  (void)cw;
  (void)ch;
  Mtl *m = DEV(g);
  if (!m->layer) {
    return 0;
  }
  if (!m->layer_ready) {
    @autoreleasepool {
      CAMetalLayer *l = m->layer;
      l.device = m->dev;
      l.pixelFormat = MTLPixelFormatBGRA8Unorm;
      l.framebufferOnly = YES;
      l.presentsWithTransaction = NO;
      l.opaque = !g->alpha;
      CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
      l.colorspace = cs;
      CGColorSpaceRelease(cs);
    }
    m->layer_ready = 1;
  }
  return 1;
}

/* mtl_context.mm present(): the frame's work is committed; then, once fewer drawables are in
 * flight than the latency allows, the frame is drawn into the next drawable in a command buffer
 * of its own and presented. Drawables rotate, so the whole frame goes out every time (the dirty
 * and copy rects are for flip-model swap chains). */
static int mtl_present(BuiGpu *g, int whole, const BuiGpuRect *copy, int n_copy,
                       const BuiGpuRect *dirty, int n_dirty)
{
  (void)whole;
  (void)copy;
  (void)n_copy;
  (void)dirty;
  (void)n_dirty;
  Mtl *m = DEV(g);
  @autoreleasepool {
    frame_commit(m);
    const int lose = m->lose_once;
    m->lose_once = 0;
    if (lose == 1) {
      return BUI_PRESENT_LOST;
    }
    if (__atomic_load_n(&m->lost, __ATOMIC_ACQUIRE)) {
      return BUI_PRESENT_LOST;
    }
    const int64_t lat = __atomic_load_n(&m->avg_latency_us, __ATOMIC_ACQUIRE);
    const int limit = lat > 150000 ? 1 : lat > 75000 ? 2 : MTL_MAX_DRAWABLES;
    while (__atomic_load_n(&m->in_flight, __ATOMIC_ACQUIRE) >= limit) {
      usleep(1000);
    }
    const CGSize size = CGSizeMake(g->w, g->h);
    if (!CGSizeEqualToSize(m->layer.drawableSize, size)) {
      m->layer.drawableSize = size;
    }
    id<CAMetalDrawable> drawable = [m->layer nextDrawable];
    if (!drawable) {
      return BUI_PRESENT_OCCLUDED;
    }
    id<MTLCommandBuffer> cmd = [m->queue commandBuffer];
    MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
    pd.colorAttachments[0].texture = drawable.texture;
    pd.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    pd.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> e = [cmd renderCommandEncoderWithDescriptor:pd];
    if (!e) {
      return BUI_PRESENT_LOST;
    }
    [e setRenderPipelineState:m->present];
    [e setFragmentTexture:m->frame atIndex:0];
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    [cmd presentDrawable:drawable];
    commit(m, cmd, 1, lose == 2);
    [m->last_present release];
    m->last_present = [cmd retain];
  }
  return BUI_PRESENT_OK;
}

static void mtl_submit(BuiGpu *g)
{
  @autoreleasepool {
    frame_commit(DEV(g));
  }
}

static int mtl_read(BuiGpu *g, uint32_t *dst, int w, int h)
{
  Mtl *m = DEV(g);
  int ok = 0;
  @autoreleasepool {
    const size_t row = (size_t)w * 4;
    id<MTLBuffer> buf = [m->dev newBufferWithLength:row * h options:MTLResourceStorageModeShared];
    id<MTLBlitCommandEncoder> blit = buf ? blit_encoder(m) : nil;
    if (!blit) {
      [buf release];
      return 0;
    }
    [blit copyFromTexture:m->frame
                   sourceSlice:0
                   sourceLevel:0
                  sourceOrigin:MTLOriginMake(0, 0, 0)
                    sourceSize:MTLSizeMake(w, h, 1)
                      toBuffer:buf
             destinationOffset:0
        destinationBytesPerRow:row
      destinationBytesPerImage:row * h];
    id<MTLCommandBuffer> cmd = frame_commit(m);
    [cmd waitUntilCompleted];
    /* `lost`: the copy may be fine, but the frame lacks work that failed before it */
    if (cmd.status == MTLCommandBufferStatusCompleted &&
        !__atomic_load_n(&m->lost, __ATOMIC_ACQUIRE))
    {
      memcpy(dst, buf.contents, row * h); /* BGRA8 bytes: 0xAARRGGBB little-endian words */
      ok = 1;
    }
    [buf release];
  }
  return ok;
}

/* Only windows wait for the answer: nothing polls an offscreen raster. */
static int mtl_state(BuiGpu *g)
{
  Mtl *m = DEV(g);
  if (!m->layer) {
    return 1;
  }
  /* read before `lost`: a handler sets that first */
  const int running = __atomic_load_n(&m->running, __ATOMIC_ACQUIRE);
  return __atomic_load_n(&m->lost, __ATOMIC_ACQUIRE) ? -1 : running == 0 ? 1 : 2;
}

/** \} */

const BuiGpuOps bui_gpu_metal_ops = {
    BUI_GPU_API_METAL,
    mtl_init,
    mtl_exit,
    mtl_tex_create,
    mtl_tex_update,
    mtl_tex_free,
    mtl_fx_build,
    mtl_fx_free,
    mtl_target,
    mtl_draw,
    mtl_clear,
    mtl_swap,
    mtl_present,
    mtl_submit,
    mtl_read,
    mtl_state,
};

#endif /* __APPLE__ && BUI_GPU */
