// FNVVR 19/11 (user: "Anti-serrilhado" with SMAA before FSR 1): SMAA 1x's three passes for Direct3D 9 (vs_3_0 / ps_3_0),
// SMAA.hlsl (iryoku/smaa, MIT, LICENSE-SMAA.txt) at its High preset, luma edges. One of PASS_EDGE, PASS_BLEND,
// PASS_NEIGHBOUR is defined before this text, then SMAA.hlsl, then this. c0 the target's half-pixel shift (-1 / width,
// 1 / height), c1 SMAA_RT_METRICS (1 / width, 1 / height, width, height).
#pragma once

static const char g_smaaPrefix[] = R"(
float4 shift     : register(c0);
float4 rtMetrics : register(c1);
#define SMAA_RT_METRICS rtMetrics
#define SMAA_HLSL_3 1
#define SMAA_PRESET_HIGH 1
)";

static const char g_smaaPasses[] = R"(
float2 quadUv(float2 p) { return float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5); }
float4 quadPos(float2 p) { return float4(p.x + shift.x, p.y + shift.y, 0.0, 1.0); }

#ifdef PASS_EDGE
sampler2D colorTex : register(s0);
void VS(float2 p : POSITION, out float4 pos : POSITION, out float2 uv : TEXCOORD0,
        out float4 o0 : TEXCOORD1, out float4 o1 : TEXCOORD2, out float4 o2 : TEXCOORD3) {
  pos = quadPos(p);
  uv  = quadUv(p);
  float4 o[3];
  SMAAEdgeDetectionVS(uv, o);
  o0 = o[0]; o1 = o[1]; o2 = o[2];
}
float4 PS(float2 uv : TEXCOORD0, float4 o0 : TEXCOORD1, float4 o1 : TEXCOORD2, float4 o2 : TEXCOORD3) : COLOR {
  float4 o[3] = { o0, o1, o2 };
  return float4(SMAALumaEdgeDetectionPS(uv, o, colorTex), 0.0, 0.0);
}
#endif

#ifdef PASS_BLEND
sampler2D edgesTex  : register(s0);
sampler2D areaTex   : register(s1);
sampler2D searchTex : register(s2);
void VS(float2 p : POSITION, out float4 pos : POSITION, out float2 uv : TEXCOORD0, out float2 pix : TEXCOORD1,
        out float4 o0 : TEXCOORD2, out float4 o1 : TEXCOORD3, out float4 o2 : TEXCOORD4) {
  pos = quadPos(p);
  uv  = quadUv(p);
  float4 o[3];
  SMAABlendingWeightCalculationVS(uv, pix, o);
  o0 = o[0]; o1 = o[1]; o2 = o[2];
}
float4 PS(float2 uv : TEXCOORD0, float2 pix : TEXCOORD1, float4 o0 : TEXCOORD2, float4 o1 : TEXCOORD3, float4 o2 : TEXCOORD4) : COLOR {
  float4 o[3] = { o0, o1, o2 };
  return SMAABlendingWeightCalculationPS(uv, pix, o, edgesTex, areaTex, searchTex, float4(0.0, 0.0, 0.0, 0.0));
}
#endif

#ifdef PASS_NEIGHBOUR
sampler2D colorTex : register(s0);
sampler2D blendTex : register(s1);
void VS(float2 p : POSITION, out float4 pos : POSITION, out float2 uv : TEXCOORD0, out float4 o0 : TEXCOORD1) {
  pos = quadPos(p);
  uv  = quadUv(p);
  SMAANeighborhoodBlendingVS(uv, o0);
}
float4 PS(float2 uv : TEXCOORD0, float4 o0 : TEXCOORD1) : COLOR {
  return float4(SMAANeighborhoodBlendingPS(uv, o0, colorTex, blendTex).rgb, 1.0);
}
#endif
)";
