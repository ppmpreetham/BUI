/* HLSL entry points of bui_ui.bsl.hh (gpu/shaders/build.sh compiles each stage). Instances and
 * vertices come through the input layouts in gpu_dx.c.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

QuadOut bui_vs_quad(uint vid : SV_VertexID, Inst inst)
{
  return vs_quad(vid, inst);
}
float4 bui_ps_quad(QuadOut v) : SV_Target
{
  return ps_quad(v);
}
TriOut bui_vs_tri(TriIn i)
{
  return vs_tri(i);
}
float4 bui_ps_tri(TriOut i) : SV_Target
{
  return ps_tri(i);
}
MeshOut bui_vs_mesh(MeshIn i)
{
  return vs_mesh(i);
}
float4 bui_ps_mesh(MeshOut i) : SV_Target
{
  return ps_mesh(i);
}
