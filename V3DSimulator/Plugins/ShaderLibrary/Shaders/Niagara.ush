#ifndef NIAGARA_HLSL
#define NIAGARA_HLSL

// Copyright © 2026 BxKangKi. Licensed under the MIT License.
// Niagara.ush
#pragma once

// /Plugin/ShaderLibrary/Niagara.hlsl

float2 WorldToUV(float3 POSITION, float4x4 MATRIX_VAR)
{
    float3 toPos = MATRIX_VAR[0].xyz  - POSITION;

    // Ortho half sizes
    float halfW = MATRIX_VAR[0].w * 0.5;
    float halfH = (MATRIX_VAR[0].w / MATRIX_VAR[1].w) * 0.5;

    // Project to capture camera's local axes
    float localX = dot(toPos, MATRIX_VAR[1].xyz);
    float localY = dot(toPos, MATRIX_VAR[2].xyz);

    // Normalize to [-half, half] => [0,1]
    float u = 0.5 + (localX / (halfW)) * 0.5;
    float v = 0.5 + (localY / (halfH)) * 0.5;

    return clamp(float2(1.0 - u, v), 0.0, 1.0); // 텍스쳐 Y-flip 필요 여부에 따라 1-v or v
}

bool DepthCheck(float4 SAMPLE_DEPTH, float PARTICLE_DEPTH)
{
    float depth = (SAMPLE_DEPTH.r / 255.0) + (SAMPLE_DEPTH.g / pow(255.0, 2.0)) + (SAMPLE_DEPTH.b / pow(255.0, 3.0));
    //float depth = SAMPLE_DEPTH.r * 255.0 + SAMPLE_DEPTH.g * 255.0 * 255.0 + SAMPLE_DEPTH.b * 255.0 * 255.0 * 255.0;
    //float depth = SAMPLE_DEPTH.r * 255 + SAMPLE_DEPTH.g * 255 + SAMPLE_DEPTH.b * 255;
    //if (depth > 0.0f)
    if (depth > PARTICLE_DEPTH)
    {
        return true;
    }
    else
    {
        return false;
    }
}
#include "/Plugin/ShaderLibrary/WeatherDepth.ush"

// The stock emitter simulates in local space. CPU rows convert its offsets to world axes.
// Legacy upward captures have a positive final W and keep their original binary roof mask.
void RS_RainRoofProject(float3 Position, float4x4 M, out float2 UV, out float ReceiverZ)
{
    if (M[3].w >= 0.0f) { UV = WorldToUV(Position,M); ReceiverZ = -3e20f; return; }
    float3 P=Position-M[0].xyz;
    if (M[3].w == -32768.0f)
    {
        int2 Pixel;
        bool InGrid = RS_RollingRoofPixel(P.xy * M[0].w, int2(M[1].w,M[2].w), 128, Pixel);
        UV = (float2(Pixel) + 0.5f) / 128.0f;
        // Outside the rolling grid the sky is open. This sentinel also prevents
        // a clamped texture sample from killing the entire outer emitter.
        ReceiverZ = InGrid ? P.z : 3.0e20f;
        return;
    }
    if (M[3].w<=-16384.0f)
    {
        // The authored emitter is local to the camera. Its surrounding nine tiles have
        // deterministic slots, so the existing Niagara graph still needs only one sample.
        float2 PagePoint=float2(dot(P,M[1].xyz),dot(P,M[2].xyz))*M[0].w;
        int2 D=(int2)floor(PagePoint);
        int Code=(int)(-M[3].w)-16384;
        int Columns=Code/9, Residue=Code%9;
        int Slot=RS_PosMod3(Residue%3+D.x)+3*RS_PosMod3(Residue/3+D.y);
        int2 Pixel=RS_SlotOrigin(Slot,Columns)+RS_ChunkTexel(frac(PagePoint));
        UV=(float2(Pixel)+0.5f)/float2(M[1].w,M[2].w);
        ReceiverZ=all(abs(D)<=1) ? dot(P,M[3].xyz) : -2.e20f;
        return;
    }
    // Compatibility for actors that still provide the previous padded-map transform.
    float2 LegacyUV=RS_WeatherDepthUV(float2(dot(P,M[1].xyz),dot(P,M[2].xyz)),M[0].w);
    float Side=-M[3].w;
    float2 Texel=(clamp(floor(LegacyUV*Side),0.0f,Side-1.0f)+0.5f)/Side;
    UV=RS_WeatherPlaneUV(Texel,0);
    ReceiverZ=RS_WeatherMapped(LegacyUV) ? dot(P,M[3].xyz) : -2e20f;
}
bool RS_RainRoofBlocked(float4 Roof, float ReceiverZ)
{
    if (ReceiverZ > 2.5e20f) return false;
    if (ReceiverZ < -2.5e20f) return DepthCheck(Roof,0.0f);
    return Roof.r > ReceiverZ + 1.0f;
}
#endif
