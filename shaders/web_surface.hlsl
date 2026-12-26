// Shared mesh and alpha-test variants for the browser G-buffer and shadow atlas.
cbuffer Frame : register(b0) {
    float4x4 vp;
    float4x4 inverseVP;
    float4x4 lightVP[4];
};
cbuffer Object : register(b1) {
    float4x4 model;
    float4x4 inverseModel;
    float4 color;
    float4 params; // roughness, metallic, specular, alpha cutoff
    float4 emission; // rgb, signed normal strength
    float4 transformUV;
    float4 options; // occlusion, unlit, tangent orientation, reserved
};
struct Vertex {
    [[vk::location(0)]] float3 p : POSITION;
    [[vk::location(1)]] float3 n : NORMAL;
    [[vk::location(2)]] float4 t : TANGENT;
    [[vk::location(3)]] float2 uv : TEXCOORD0;
    [[vk::location(4)]] float4 tint : COLOR0;
};
struct Varying {
    float4 p : SV_Position;
    float2 uv : TEXCOORD0;
    float4 tint : COLOR0;
#ifndef SHADOW
    float3 n : TEXCOORD1;
    float4 t : TEXCOORD2;
#endif
};
#ifdef VERTEX
Varying main(Vertex v, uint instance: SV_InstanceID) {
    Varying o;
    float4 world = mul(model, float4(v.p,1));
#ifdef SHADOW
    o.p = mul(lightVP[min(instance,3u)],world);
#else
    o.p = mul(vp,world);
    o.n = mul(v.n,(float3x3)inverseModel);
    o.t = float4(mul((float3x3)model,v.t.xyz), v.t.w*options.z);
#endif
    o.uv = v.uv*transformUV.xy+transformUV.zw;
    o.tint = color*v.tint;
    return o;
}
#else
Texture2D base : register(t0);
SamplerState linearRepeat : register(s0);
#ifdef SHADOW
void main(Varying i) {
    clip(base.Sample(linearRepeat,i.uv).a*i.tint.a-params.w);
}
#else
Texture2D normalMap : register(t1);
Texture2D orm : register(t2);
Texture2D ao : register(t3);
Texture2D emissive : register(t4);
struct Surface {
    float4 albedo : SV_Target0;
    float4 normal : SV_Target1;
    float4 radiance : SV_Target2;
    float4 factors : SV_Target3;
};
Surface main(Varying i) {
    float4 c = base.Sample(linearRepeat,i.uv)*i.tint;
    float2 xy = normalMap.Sample(linearRepeat,i.uv).rg*2-1;
    float2 rm = orm.Sample(linearRepeat,i.uv).gb*params.xy;
    float occlusion = saturate(lerp(1,ao.Sample(linearRepeat,i.uv).r,options.x));
    float3 light = emission.rgb*emissive.Sample(linearRepeat,i.uv).rgb;
    clip(c.a-params.w);
    float3 n = normalize(i.n);
    float3 t = i.t.xyz - dot(i.t.xyz,n)*n;
    if (dot(t,t)>1e-8 && abs(emission.a)>0) {
        t = normalize(t);
        xy *= float2(abs(emission.a),emission.a);
        n = normalize(t*xy.x + cross(n,t)*i.t.w*xy.y + n*sqrt(max(.001,1-dot(xy,xy))));
    }
    Surface o;
    o.albedo = float4(c.rgb,saturate(rm.y));
    o.normal = float4(n,clamp(rm.x,.06,1));
    o.radiance = float4(light,occlusion);
    o.factors = float4(params.z,options.y,0,1);
    return o;
}
#endif
#endif
