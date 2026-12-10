/* HLSL (shader model 4.0) prelude of bui_ui.bsl.hh: maps Blender's shared shader syntax to HLSL,
 * as Blender's compat files map it to GLSL and MSL.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#define mix lerp
#define atan(y, x) atan2(y, x)
#define floatBitsToUint asuint
#define gpu_discard_fragment() discard
#define texelFetch(t, texel, lod) (t).Load(int3((texel), (lod)))
#define texture(t, s, uv) (t).Sample((s), (uv))

/* Interface qualifiers: semantics (Blender's [[attribute(n)]], [[flat]], [[position]]). */
#define BUI_ATTR(type, name, semantic, loc) type name : semantic;
#define BUI_FLAT(type, name, semantic) nointerpolation type name : semantic;
#define BUI_SMOOTH(type, name, semantic) type name : semantic;
#define BUI_POSITION(name) float4 name : SV_Position;

/* Resources are globals: b#, t#, s# by slot. */
#define BUI_HLSL_UNIFORM(type, name, slot) \
  cbuffer name##_cb : register(b##slot) \
  { \
    type name; \
  };
#define BUI_HLSL_TEXTURE(type, name, slot) Texture2D<type##4> name : register(t##slot);
#define BUI_HLSL_SAMPLER(name, slot) SamplerState name : register(s##slot);
#define BUI_SHADER_BEGIN BUI_RESOURCES(BUI_HLSL_UNIFORM, BUI_HLSL_TEXTURE, BUI_HLSL_SAMPLER)
#define BUI_SHADER_END
