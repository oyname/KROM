// =============================================================================
// KROM Engine - shaders/shadow_denoise.hlsl
// Denoiser of the soft ray-traced shadows in the shadow mask (one ray per pixel
// to a random point of the light, addons/shadow/ShadowDenoise.cpp).
//   KROM_SHADOW_DENOISE_BLUR     finds the width of the penumbra around a pixel
//                                and blurs each mask channel that far, on the
//                                surface of the pixel
//   KROM_SHADOW_DENOISE_RESOLVE  a second, smaller blur, then blended into the
//                                reprojected history (written with the mask)
// Where all pixels around agree (fully lit, fully shadowed, shadow maps) the
// mask is kept as it is, so contacts stay sharp. A pixel only takes values from
// pixels on its surface whose channel holds the same light.
// =============================================================================

#include "shadow_penumbra_code.hlsl"

cbuffer PerFrame : register(b0)
{
    float4x4 viewMatrix;
    float4x4 projMatrix;
    float4x4 viewProjMatrix;
    float4x4 invViewProjMatrix;
    float4   cameraPositionWS;
};

cbuffer ShadowDenoise : register(b3)
{
    float4x4 previousViewProj;
    float4x4 previousInvViewProj;
    float4   channelAge;       // frames the history of each channel holds its lights, 0 = not to be used
    float4   denoiseParams;    // y: frame number, z: least weight of this frame, w: box width
    float4   sampleOffset;     // of the mask's depth sample from the pixel centre (MSAA), xy: this frame, zw: the history's
};

Texture2D<float4> tMask    : register(t8);    // raw mask / first blur
Texture2D<float4> tRadius  : register(t9);    // light and penumbra width / blur radius per channel (shadow_penumbra_code.hlsl)
Texture2D<float2> tSurface : register(t10);   // x: device depth, y: packed normal
Texture2D<float2> tHistorySurface : register(t11);   // x: device depth, y: lights and frames gathered (KromPackShadowHistory)
Texture2D<float4> tHistory : register(t23);

static int2   gSize;
static float  gViewDistance;

// World position of a pixel's depth sample.
float3 PositionWith(float4x4 inverseViewProj, float2 offset, int2 pixel, float depth)
{
    const float2 uv = (float2(pixel) + 0.5f + offset) / float2(gSize);
    const float4 h = mul(inverseViewProj, float4(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f, depth, 1.0f));
    return h.xyz / max(abs(h.w), 1e-6f);
}

float3 PositionAt(int2 pixel, float depth)
{
    return PositionWith(invViewProjMatrix, sampleOffset.xy, pixel, depth);
}

// Where a clip position lies in the image, in pixels; pixel centres (that is,
// their depth samples) at .5.
float2 PixelOf(float4 clip, float2 offset)
{
    return float2(clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f) * float2(gSize) - offset;
}

// 1 where position lies in the plane through P, 0 off it.
float PlaneWeight(float3 P, float3 N, float3 position)
{
    const float tolerance = 0.005f + 0.003f * gViewDistance;
    return saturate(2.0f - abs(dot(N, position - P)) / tolerance);
}

// KromPackMaskNormal in pbr_forward_plus.ps.hlsl: octahedral, 12 bits per axis.
float3 UnpackNormal(float packed)
{
    const float hi = floor(packed / 4096.0f);
    const float2 e = float2(hi, packed - hi * 4096.0f) / 4095.0f * 2.0f - 1.0f;
    float3 n = float3(e, 1.0f - abs(e.x) - abs(e.y));
    if (n.z < 0.0f)
        n.xy = (1.0f - abs(n.yx)) * float2(n.x >= 0.0f ? 1.0f : -1.0f, n.y >= 0.0f ? 1.0f : -1.0f);
    return normalize(n);
}

// 1 on the surface through P, 0 off it.
float SurfaceWeight(float3 P, float3 N, int2 q, float2 surface)
{
    if (surface.x <= 0.0f)
        return 0.0f;
    return PlaneWeight(P, N, PositionAt(q, surface.x)) * saturate(dot(N, UnpackNormal(surface.y)) * 2.0f - 0.5f);
}

// Turn of the sample disk per pixel, frame and pass. A plain hash, not the
// gradient noise that aims the rays: with the same pattern in both the samples
// meet the same rays again and dots remain.
float Noise(int2 pixel, uint salt)
{
    uint v = uint(pixel.x) * 73856093u ^ uint(pixel.y) * 19349663u ^ (uint(denoiseParams.y) * 2u + salt) * 83492791u;
    v = (v ^ (v >> 16u)) * 0x45d9f3bu;
    v = (v ^ (v >> 16u)) * 0x45d9f3bu;
    v ^= v >> 16u;
    return float(v & 0xFFFFu) / 65536.0f;
}

// Mean of one channel over a disk on the surface (world radius), 8 samples;
// code: what tRadius holds in this pixel.
float BlurChannel(int2 pixel, float3 P, float3 N, float4 pick, float4 code, float radius, float turn)
{
    const float3 up = abs(N.y) < 0.9f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 T = normalize(cross(up, N));
    const float3 B = cross(N, T);
    float sum = dot(tMask.Load(int3(pixel, 0)), pick);
    float weight = 1.0f;
    [loop]
    for (uint i = 0u; i < 8u; ++i)
    {
        const float r = sqrt((float(i) + 0.5f) / 8.0f) * radius;
        float s, c;
        sincos(float(i) * 2.39996323f + turn, s, c);
        const float4 clip = mul(viewProjMatrix, float4(P + (T * c + B * s) * r, 1.0f));
        if (clip.w <= 1e-4f)
            continue;
        const int2 q = int2(floor(PixelOf(clip, sampleOffset.xy)));
        if (any(q < 0) || any(q >= gSize))
            continue;
        const float w = SurfaceWeight(P, N, q, tSurface.Load(int3(q, 0))) *
                        dot(KromSamePenumbraLight(code, tRadius.Load(int3(q, 0))), pick);
        sum += dot(tMask.Load(int3(q, 0)), pick) * w;
        weight += w;
    }
    return sum / weight;
}

float4 ChannelPick(uint c)
{
    return float4(c == 0u ? 1.0f : 0.0f, c == 1u ? 1.0f : 0.0f, c == 2u ? 1.0f : 0.0f, c == 3u ? 1.0f : 0.0f);
}

#if defined(KROM_SHADOW_DENOISE_BLUR)
struct BlurOutput
{
    float4 mask   : SV_Target0;
    float4 radius : SV_Target1;
};

BlurOutput main(float4 positionCS : SV_POSITION)
{
    uint w, h;
    tMask.GetDimensions(w, h);
    gSize = int2(w, h);
    const int2 pixel = int2(positionCS.xy);
    BlurOutput o;
    o.mask = tMask.Load(int3(pixel, 0));
    o.radius = 0.0f;
    const float2 surface = tSurface.Load(int3(pixel, 0));
    if (surface.x <= 0.0f)
        return o;
    // Penumbra width: mean over the rays that hit something nearby. Rays that
    // reached the light know nothing about it.
    const float4 centre = tRadius.Load(int3(pixel, 0));
    if (dot(abs(centre), 1.0f.xxxx) == 0.0f)
        return o;   // only shadow maps and hard shadows here
    const float4 soft = float4(centre > 0.5f);
    o.radius = (KromPenumbraLight(centre) * 256.0f + 1.0f) * soft;
    float4 low = o.mask;
    float4 high = o.mask;
    // Most pixels are fully lit or fully shadowed: a look at the mask alone
    // sorts them out before the surfaces are compared.
    [loop]
    for (uint k = 0u; k < 16u; ++k)
    {
        const int2 q = clamp(pixel + int2(int(k & 3u) * 2 - 3, int(k >> 2u) * 2 - 3), int2(0, 0), gSize - 1);
        const float4 value = tMask.Load(int3(q, 0));
        low = min(low, value);
        high = max(high, value);
    }
    if (dot(float4(high - low > 0.01f) * soft, 1.0f.xxxx) == 0.0f)
        return o;

    const float3 P = PositionAt(pixel, surface.x);
    const float3 N = UnpackNormal(surface.y);
    gViewDistance = length(P - cameraPositionWS.xyz);
    low = o.mask;
    high = o.mask;
    float4 widths = KromPenumbraWidth(centre);
    float4 hits = float4(widths > 0.0f);
    [loop]
    for (uint i = 0u; i < 16u; ++i)
    {
        const int2 q = pixel + int2(int(i & 3u) * 2 - 3, int(i >> 2u) * 2 - 3);
        if (any(q < 0) || any(q >= gSize) || SurfaceWeight(P, N, q, tSurface.Load(int3(q, 0))) < 0.5f)
            continue;
        const float4 code = tRadius.Load(int3(q, 0));
        const float4 same = KromSamePenumbraLight(centre, code);
        const float4 value = lerp(o.mask, tMask.Load(int3(q, 0)), same);
        const float4 width = KromPenumbraWidth(code) * same;
        low = min(low, value);
        high = max(high, value);
        widths += width;
        hits += float4(width > 0.0f);
    }
    const float4 active = float4(high - low > 0.01f) * float4(hits > 0.0f) * soft;
    if (dot(active, 1.0f.xxxx) <= 0.0f)
        return o;

    // No wider than 40 pixels; at least wide enough to reach the neighbours.
    const float pixelWorld = length(PositionAt(pixel + int2(1, 0), surface.x) - P);
    const float4 radius = clamp(widths / max(hits, 1.0f) * 0.4f, 1.5f * pixelWorld, 40.0f * pixelWorld);
    const float turn = Noise(pixel, 0u) * 6.2831853f;
    [loop]
    for (uint c = 0u; c < 4u; ++c)
    {
        const float4 pick = ChannelPick(c);
        if (dot(active, pick) <= 0.0f)
            continue;
        const float value = BlurChannel(pixel, P, N, pick, centre, dot(radius, pick), turn);
        o.mask = lerp(o.mask, value.xxxx, pick);
        o.radius = lerp(o.radius, KromEncodePenumbra(dot(KromPenumbraLight(centre), pick), dot(radius, pick)).xxxx, pick);
    }
    return o;
}

#elif defined(KROM_SHADOW_DENOISE_RESOLVE)
// Returns the mask; gathered: lights and frames in it, 0 where no soft light reaches.
float4 Resolve(int2 pixel, float2 surface, out float gathered)
{
    gathered = 0.0f;
    float4 current = tMask.Load(int3(pixel, 0));
    if (surface.x <= 0.0f)
        return current;
    const float4 code = tRadius.Load(int3(pixel, 0));
    const float4 soft = float4(code > 0.5f);
    if (dot(soft, 1.0f.xxxx) == 0.0f)
        return current;
    const float4 light = KromPenumbraLight(code) * soft;
    gathered = KromPackShadowHistory(light, soft);
    const float3 P = PositionAt(pixel, surface.x);
    const float3 N = UnpackNormal(surface.y);
    gViewDistance = length(P - cameraPositionWS.xyz);

    const float4 radius = KromPenumbraWidth(code);
    const float turn = Noise(pixel, 1u) * 6.2831853f;
    [loop]
    for (uint c = 0u; c < 4u; ++c)
    {
        const float4 pick = ChannelPick(c);
        if (dot(radius, pick) > 0.0f)
            current = lerp(current, BlurChannel(pixel, P, N, pick, code, dot(radius, pick) * 0.5f, turn).xxxx, pick);
    }
    if (dot(channelAge, 1.0f.xxxx) == 0.0f)
        return current;

    // The four pixels around this point in the last frame. Those that showed
    // another surface (uncovered since, another camera) do not count, nor the
    // channels that held another light or none there.
    const float4 clip = mul(previousViewProj, float4(P, 1.0f));
    if (clip.w <= 1e-4f)
        return current;
    const float2 at = PixelOf(clip, sampleOffset.zw) - 0.5f;
    const int2 corner = int2(floor(at));
    const float2 part = at - float2(corner);
    float4 history = 0.0f;
    float4 frames = 0.0f;
    float4 weight = 0.0f;
    [loop]
    for (uint k = 0u; k < 4u; ++k)
    {
        const int2 side = int2(int(k & 1u), int(k >> 1u));
        const int2 q = corner + side;
        if (any(q < 0) || any(q >= gSize))
            continue;
        const float2 last = tHistorySurface.Load(int3(q, 0));
        if (last.x <= 0.0f)
            continue;
        const float2 share = lerp(1.0f - part, part, float2(side));
        float4 lastLight, lastFrames;
        KromUnpackShadowHistory(last.y, lastLight, lastFrames);
        const float4 w = share.x * share.y * PlaneWeight(P, N, PositionWith(previousInvViewProj, sampleOffset.zw, q, last.x)) *
                         float4(lastFrames > 0.5f) * float4(lastLight == light);
        history += tHistory.Load(int3(q, 0)) * w;
        frames += lastFrames * w;
        weight += w;
    }
    const float4 usable = soft * float4(weight >= 0.02f) * float4(channelAge > 0.5f);
    if (dot(usable, 1.0f.xxxx) == 0.0f)
        return current;
    history /= max(weight, 0.02f);
    frames = floor(frames / max(weight, 0.02f) + 0.5f) * usable;
    gathered = KromPackShadowHistory(light, min(frames + 1.0f, KROM_SHADOW_HISTORY_FULL) * soft);

    // Moving casters have no motion vectors: the history may not leave the
    // range of the pixels around that hold the same light.
    float4 m1 = 0.0f;
    float4 m2 = 0.0f;
    float4 count = 0.0f;
    [loop]
    for (uint i = 0u; i < 9u; ++i)
    {
        const int2 q = clamp(pixel + int2(int(i % 3u) - 1, int(i / 3u) - 1) * 2, int2(0, 0), gSize - 1);
        const float4 same = KromSamePenumbraLight(code, tRadius.Load(int3(q, 0)));
        const float4 value = tMask.Load(int3(q, 0)) * same;
        m1 += value;
        m2 += value * value;
        count += same;
    }
    count = max(count, 1.0f);
    m1 /= count;
    // The slack takes the flicker off the faint end of a penumbra, where most
    // frames see no hit at all.
    const float4 extent = max(sqrt(max(m2 / count - m1 * m1, 0.0f)) * denoiseParams.w, 0.04f * float4(radius > 0.0f) + 0.02f);
    history = clamp(history, m1 - extent, m1 + extent);
    // A short history (new surface, new light in the channel) is an even mean
    // of its frames, a long one takes denoiseParams.z of the new frame.
    const float4 newWeight = lerp(max(1.0f / (frames + 1.0f), denoiseParams.z), denoiseParams.z,
                                  float4(frames >= KROM_SHADOW_HISTORY_FULL));
    return saturate(lerp(current, history, usable * (1.0f - newWeight)));
}

struct ResolveOutput
{
    float4 history : SV_Target0;
    float4 mask    : SV_Target1;
    float2 surface : SV_Target2;   // for tHistorySurface of the next frame
};

ResolveOutput main(float4 positionCS : SV_POSITION)
{
    uint w, h;
    tMask.GetDimensions(w, h);
    gSize = int2(w, h);
    const int2 pixel = int2(positionCS.xy);
    const float2 surface = tSurface.Load(int3(pixel, 0));
    float gathered;
    ResolveOutput o;
    o.history = Resolve(pixel, surface, gathered);
    o.mask = o.history;
    o.surface = float2(surface.x, gathered);
    return o;
}
#endif
