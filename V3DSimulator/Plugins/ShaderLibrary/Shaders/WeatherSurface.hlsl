// Copyright © 2026 BxKangKi. Licensed under the MIT License.
#ifndef RS_WEATHER_SURFACE_USH
#define RS_WEATHER_SURFACE_USH

// Real-time GPU orthographic SceneDepth ceiling & water-bound mask (12.5 cm/texel).
// Map = (Resolution, OrthoWidthCm, BiasCm), HistoryGrid.x = MaxValidDepthCm.
// Capture looks straight down (-Z): SceneDepth = CaptureZ - HitZ, ReceiverDepth = -D.z.
float RS_EvalRealtimeDepthTexel(int2 Pix, int MaxIdx, float ReceiverDepth, float Bias, float MaxDepth, Texture2D Roof)
{
    int2 Clamped = clamp(Pix, int2(0, 0), int2(MaxIdx, MaxIdx));
    float Depth = Roof.Load(int3(Clamped, 0)).r;
    // Depth <= 1.0f is an unrendered/empty texel; Depth >= MaxDepth is clear sky.
    bool Sheltered = (Depth > 1.0f) && (Depth < MaxDepth) && (Depth + Bias < ReceiverDepth);
    return Sheltered ? 0.0f : 1.0f;
}

float RS_RealtimeDepthExposure(float3 D, float3 Map, float MaxDepth, Texture2D Roof)
{
    float Res = max(Map.x, 1.0f);
    float InvWidth = 1.0f / max(Map.y, 1.0f);
    float2 UV = 0.5f + float2(D.y, -D.x) * InvWidth;
    float BoxDist = max(abs(UV.x - 0.5f), abs(UV.y - 0.5f)) * 2.0f;
    if (BoxDist >= 0.995f) return 1.0f;

    float2 TexCoord = UV * Res - 0.5f;
    int2 Base = (int2)floor(TexCoord);
    float2 F = frac(TexCoord);
    int MaxIdx = (int)Res - 1;
    float ReceiverDepth = -D.z;

    // Separable quadratic B-spline weights over a 3x3 neighborhood (continuous sub-texel PCF).
    float wx[3];
    float wy[3];
    wx[0] = 0.5f * (1.0f - F.x) * (1.0f - F.x);
    wx[1] = 0.75f - (F.x - 0.5f) * (F.x - 0.5f);
    wx[2] = 0.5f * F.x * F.x;
    wy[0] = 0.5f * (1.0f - F.y) * (1.0f - F.y);
    wy[1] = 0.75f - (F.y - 0.5f) * (F.y - 0.5f);
    wy[2] = 0.5f * F.y * F.y;

    float Sum = 0.0f;
    [unroll] for (int dy = -1; dy <= 1; ++dy)
    {
        float Row = 0.0f;
        [unroll] for (int dx = -1; dx <= 1; ++dx)
        {
            Row += RS_EvalRealtimeDepthTexel(Base + int2(dx, dy), MaxIdx, ReceiverDepth, Map.z, MaxDepth, Roof) * wx[dx + 1];
        }
        Sum += Row * wy[dy + 1];
    }
    float LocalExposure = smoothstep(0.05f, 0.95f, saturate(Sum));
    // Softly blend the orthographic box border into global open-sky exposure.
    float BoxFade = smoothstep(0.50f, 0.98f, BoxDist);
    return lerp(LocalExposure, 1.0f, BoxFade);
}

// Ground and Observer share a coarse LWC origin.
// Signature matches M_WeatherDecal custom node inputs verbatim.
float3 RS_WeatherSurface(float3 Ground, float3 ToEye, float3 Grid, float3 Observer,
    float3 State, float3 Map, float3 PatternOffset, float3 HistoryGrid, float3 CombinedGrid, Texture2D Roof,
    SamplerState RoofSampler, Texture2D History, SamplerState HistorySampler,
    out float SurfaceRoughness, out float SurfaceOpacity)
{
    SurfaceOpacity = 0.0f;
    SurfaceRoughness = 1.0f;

    // Early out when weather stock is zero or depth capture is not yet active (prevents frame-0 gray flash).
    if (CombinedGrid.z > -1.5f || (State.x <= 0.0005f && State.y <= 0.0005f)) return 0.0f;

    // Global ocean underwater exclusion: PatternOffset.x > 0.5 means ocean active, PatternOffset.y is ocean local Z.
    if (PatternOffset.x > 0.5f && Ground.z <= PatternOffset.y + 2.0f) return 0.0f;

    float3 N = cross(ddx(Ground), ddy(Ground));
    N *= rsqrt(max(dot(N, N), 1e-20f));
    float Facing = dot(N, ToEye) >= 0.0f ? N.z : -N.z;
    float Slope = smoothstep(0.65f, 0.90f, Facing);
    float Distance = length(Ground - Observer);
    float Radius = max(State.z, 1.0f);
    float Edge = 1.0f - smoothstep(0.95f, 1.0f, Distance / Radius);
    if (Edge <= 0.0f || Slope <= 0.0f) return 0.0f;

    float Inner = min(0.5f * Radius, HistoryGrid.z);
    float Exposure = 1.0f;
    [branch] if (Distance < Inner)
    {
        float MaskedExposure = RS_RealtimeDepthExposure(Ground - Grid, Map, HistoryGrid.x, Roof);
        // Wide, gentle transition between masked region and global distant surface.
        float RadialBlend = smoothstep(Inner * 0.40f, Inner, Distance);
        Exposure = lerp(MaskedExposure, 1.0f, RadialBlend);
    }

    float2 Stocks = State.xy * Exposure;
    float WetNorm = smoothstep(0.0f, 1.0f, saturate(Stocks.x));
    float SnowNorm = smoothstep(0.0f, 1.0f, saturate(Stocks.y));
    float Film = Slope * WetNorm * 0.52f;
    float Powder = Slope * SnowNorm;
    float WetRoughness = lerp(0.85f, 0.12f, WetNorm);
    float Alpha = Powder + Film * (1.0f - Powder);
    float SnowShare = Powder / max(Alpha, 1e-5f);
    SurfaceOpacity = Alpha * Edge;
    SurfaceRoughness = lerp(WetRoughness, 0.88f, SnowShare);
    return lerp(float3(0.025f, 0.035f, 0.045f), float3(0.86f, 0.91f, 0.98f), SnowShare);
}
#endif
